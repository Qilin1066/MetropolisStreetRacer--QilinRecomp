// PowerVR block writes, game-free in both VRAM address views.
#include <array>
#include <cstdio>
#include <vector>

#include "pvr_vram.hpp"

int main() {
    using namespace dreamcast::detail;
    constexpr uint64_t generation = 42;
    std::vector<uint8_t> expected(kVramSize, 0xA5), actual = expected;
    std::array<uint64_t, (kVramSize >> kVramPageShift)> expected_pages{}, pages{};
    std::vector<uint8_t> bytes(16384);
    for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<uint8_t>((i * 31) ^ (i >> 6));
    struct Sample { uint32_t address, size; };
    for (const Sample sample : {Sample{0x05000FFCu, 16}, Sample{0x05001004u, 8},
                                Sample{0x047FFFF8u, 8}, Sample{0x04001FF8u, 16384},
                                Sample{0x057FC000u, 16384}}) {
        for (uint32_t i = 0; i < sample.size; i += 4) {
            const uint32_t off = (sample.address + i) & (kVramSize - 1);
            const uint32_t at = sample.address & 0x01000000u ? off
                            : ((off & 4u) << 20) | ((off >> 1) & 0x003FFFFCu) | (off & 3u);
            std::memcpy(expected.data() + at, bytes.data() + i, 4);
            expected_pages[at >> kVramPageShift] = generation;
        }
        if (!write_vram_block(actual.data(), pages.data(), generation, sample.address, bytes.data(), sample.size) ||
            actual != expected || pages != expected_pages) {
            std::fprintf(stderr, "VRAM block mismatch at %08X, %u bytes\n", sample.address, sample.size);
            return 1;
        }
    }
    for (const Sample sample : {Sample{0x05000000u, 0}, Sample{0x05000000u, 3}, Sample{0x057FFFFCu, 8},
                                Sample{0x05003FFDu, 4}, Sample{0x04001004u, 16}, Sample{0x047FFFF8u, 16}}) {
        if (write_vram_block(actual.data(), pages.data(), generation, sample.address, bytes.data(), sample.size) ||
            actual != expected || pages != expected_pages) {
            std::fprintf(stderr, "VRAM fallback changed memory at %08X, %u bytes\n", sample.address, sample.size);
            return 1;
        }
    }
}
