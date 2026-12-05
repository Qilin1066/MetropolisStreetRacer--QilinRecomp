// Bulk writes for the PowerVR2's linear and interleaved memory views.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace dreamcast::detail {

constexpr uint32_t kVramSize = 8u << 20, kVramBank = kVramSize / 2, kVramPageShift = 12;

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
