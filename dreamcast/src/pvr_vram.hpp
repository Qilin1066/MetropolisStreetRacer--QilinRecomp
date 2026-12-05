// Bulk transfers for the PowerVR2's linear and interleaved memory views.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace dreamcast::detail {

constexpr uint32_t kVramSize = 8u << 20, kVramBank = kVramSize / 2, kVramPageShift = 12;

// Texture fetches interleave one word from each bank. Split the transfer at
// the wrap so the aligned pairs use two contiguous source streams.
inline void read_vram64_block(const uint8_t* vram, uint32_t offset, uint8_t* out, uint32_t size) {
    const auto piece = [vram](uint32_t at, uint8_t* dst, uint32_t count) {
        const auto byte = [vram](uint32_t i) {
            return vram[(i & 4u) * (kVramBank / 4) + (i >> 3) * 4 + (i & 3u)];
        };
        uint32_t i = 0;
        for (; i < count && ((at + i) & 7u); ++i) dst[i] = byte(at + i);
        const uint8_t* bank0 = vram + ((at + i) >> 3) * 4;
        const uint8_t* bank1 = bank0 + kVramBank;
        for (; i + 8 <= count; i += 8) {
            std::memcpy(dst + i, bank0, 4);
            std::memcpy(dst + i + 4, bank1, 4);
            bank0 += 4;
            bank1 += 4;
        }
        for (; i < count; ++i) dst[i] = byte(at + i);
    };
    const uint32_t first = std::min(size, kVramSize - offset);
    piece(offset, out, first);
    if (first < size) piece(0, out + first, size - first);
}

// A block wholly inside one address view. The device's word path handles
// wrapping, partial words and bank alignment outside these cases.
inline bool write_vram_block(uint8_t* vram, uint64_t* pages, uint64_t generation,
                             uint32_t address, const uint8_t* bytes, uint32_t size) {
    const uint32_t start = address & (kVramSize - 1);
    if (size == 0 || size > kVramSize - start) return false;
    const auto mark = [&](uint32_t at, uint32_t count) {
        std::fill(pages + (at >> kVramPageShift), pages + ((at + count - 1) >> kVramPageShift) + 1, generation);
    };
    if (address & 0x01000000u) {
        if ((start | size) & 3u) return false;
        std::memcpy(vram + start, bytes, size);
        mark(start, size);
        return true;
    }
    if ((start | size) & 7u) return false;
    const uint32_t bank_offset = start / 2;
    uint8_t* const bank0 = vram + bank_offset;
    uint8_t* const bank1 = bank0 + kVramBank;
    for (uint32_t i = 0; i < size; i += 8) {
        std::memcpy(bank0 + i / 2, bytes + i, 4);
        std::memcpy(bank1 + i / 2, bytes + i + 4, 4);
    }
    mark(bank_offset, size / 2);
    mark(bank_offset + kVramBank, size / 2);
    return true;
}

}  // namespace dreamcast::detail
