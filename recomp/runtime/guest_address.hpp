#pragma once

#include <cstdint>

namespace qilin {

// Lifted code uses P1 addresses. With translation disabled, P0 and P2
// can reach the same physical code. Keep P3 and P4 addresses distinct.
constexpr uint32_t guest_code_address(uint32_t address) {
    const uint32_t area = address >> 29;
    return area == 5 || area <= 3 ? (address & 0x1FFFFFFFu) | 0x80000000u : address;
}

}  // namespace qilin
