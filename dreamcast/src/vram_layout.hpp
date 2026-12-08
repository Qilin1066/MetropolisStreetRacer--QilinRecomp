// PowerVR's 64-bit view alternates 32-bit words from its two VRAM banks.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>

#if defined(__x86_64__) || defined(_M_X64)
#include <emmintrin.h>
#elif defined(__aarch64__) && !defined(_MSC_VER)
#include <arm_neon.h>
#endif

namespace dreamcast::vram_layout {

constexpr uint32_t bank_bytes = 4u << 20;
constexpr uint32_t total_bytes = 2 * bank_bytes;
constexpr uint32_t linear_offset(uint32_t offset) {
    return ((offset & 4u) ? bank_bytes : 0) | ((offset >> 1) & (bank_bytes - 4)) | (offset & 3u);
}

// A write stamps physical 4 KB pages monotonically. The latest stamp in
// each group covers aligned ranges without touching their individual pages.
class WriteGenerations {
public:
    void mark(uint32_t linear, uint32_t bytes, uint64_t generation) {
        if (!bytes) return;
        const uint32_t first = linear >> kPageShift, last = (linear + bytes - 1) >> kPageShift;
        std::fill(pages_ + first, pages_ + last + 1, generation);
        std::fill(groups_ + first / kGroupPages, groups_ + last / kGroupPages + 1, generation);
    }

    uint64_t interleaved(uint32_t offset, uint32_t bytes) const {
        if (!bytes) return 0;
        if (bytes > total_bytes - offset) {
            const uint32_t first_part = total_bytes - offset;
            return std::max(interleaved(offset, first_part), interleaved(0, bytes - first_part));
        }

        const uint32_t first_word = offset / 4, last_word = (offset + bytes - 1) / 4;
        uint64_t newest = 0;
        for (uint32_t bank = 0; bank < 2; ++bank) {
            const uint32_t first = first_word + ((first_word ^ bank) & 1u);
            if (first > last_word) continue;
            const uint32_t last = last_word - ((last_word ^ bank) & 1u);
            const uint32_t base = bank * bank_bytes;
            const uint32_t first_page = (base + (first / 2) * 4) >> kPageShift;
            const uint32_t last_page = (base + (last / 2) * 4) >> kPageShift;
            newest = std::max(newest, range(first_page, last_page + 1));
        }
        return newest;
    }

private:
    static constexpr uint32_t kPageShift = 12, kGroupPages = 32;
    static constexpr uint32_t kPages = total_bytes >> kPageShift;
    uint64_t pages_[kPages]{};
    uint64_t groups_[kPages / kGroupPages]{};

    uint64_t range(uint32_t first, uint32_t end) const {
        uint64_t newest = 0;
        while (first < end && first % kGroupPages != 0) newest = std::max(newest, pages_[first++]);
        while (end - first >= kGroupPages) {
            newest = std::max(newest, groups_[first / kGroupPages]);
            first += kGroupPages;
        }
        while (first < end) newest = std::max(newest, pages_[first++]);
        return newest;
    }
};

// An aligned run entirely within one pass through VRAM (no wrap).
inline void gather_pairs(const uint8_t* a, const uint8_t* b, uint8_t* out, uint32_t pairs) {
#if defined(__x86_64__) || defined(_M_X64)
    for (; pairs >= 4; pairs -= 4, a += 16, b += 16, out += 32) {
        const auto x = _mm_loadu_si128(reinterpret_cast<const __m128i*>(a));
        const auto y = _mm_loadu_si128(reinterpret_cast<const __m128i*>(b));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out), _mm_unpacklo_epi32(x, y));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 16), _mm_unpackhi_epi32(x, y));
    }
#elif defined(__aarch64__) && !defined(_MSC_VER)
    for (; pairs >= 4; pairs -= 4, a += 16, b += 16, out += 32) {
        const auto x = vreinterpretq_u32_u8(vld1q_u8(a));
        const auto y = vreinterpretq_u32_u8(vld1q_u8(b));
        vst1q_u8(out, vreinterpretq_u8_u32(vzip1q_u32(x, y)));
        vst1q_u8(out + 16, vreinterpretq_u8_u32(vzip2q_u32(x, y)));
    }
#endif
    for (; pairs; --pairs, a += 4, b += 4, out += 8) {
        std::memcpy(out, a, 4);
        std::memcpy(out + 4, b, 4);
    }
}

inline void scatter_pairs(const uint8_t* in, uint8_t* a, uint8_t* b, uint32_t pairs) {
#if defined(__x86_64__) || defined(_M_X64)
    for (; pairs >= 4; pairs -= 4, a += 16, b += 16, in += 32) {
        const auto x = _mm_castsi128_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(in)));
        const auto y = _mm_castsi128_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(in + 16)));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(a), _mm_castps_si128(_mm_shuffle_ps(x, y, _MM_SHUFFLE(2, 0, 2, 0))));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(b), _mm_castps_si128(_mm_shuffle_ps(x, y, _MM_SHUFFLE(3, 1, 3, 1))));
    }
#elif defined(__aarch64__) && !defined(_MSC_VER)
    for (; pairs >= 4; pairs -= 4, a += 16, b += 16, in += 32) {
        const auto x = vreinterpretq_u32_u8(vld1q_u8(in));
        const auto y = vreinterpretq_u32_u8(vld1q_u8(in + 16));
        vst1q_u8(a, vreinterpretq_u8_u32(vuzp1q_u32(x, y)));
        vst1q_u8(b, vreinterpretq_u8_u32(vuzp2q_u32(x, y)));
    }
#endif
    for (; pairs; --pairs, a += 4, b += 4, in += 8) {
        std::memcpy(a, in, 4);
        std::memcpy(b, in + 4, 4);
    }
}

inline void read(const uint8_t* banks, uint32_t offset, uint8_t* out, uint32_t bytes) {
    while (bytes) {
        if (!(offset & 7u) && bytes >= 8) {
            const uint32_t pairs = std::min(bytes, total_bytes - offset) / 8;
            gather_pairs(banks + offset / 2, banks + bank_bytes + offset / 2, out, pairs);
            const uint32_t copied = pairs * 8;
            offset = (offset + copied) & (total_bytes - 1);
            out += copied;
            bytes -= copied;
        } else {
            const uint32_t copied = std::min(bytes, 4u - (offset & 3u));
            std::memcpy(out, banks + linear_offset(offset), copied);
            offset = (offset + copied) & (total_bytes - 1);
            out += copied;
            bytes -= copied;
        }
    }
}

}  // namespace dreamcast::vram_layout
