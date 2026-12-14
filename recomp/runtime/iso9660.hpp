#pragma once

#include <cstddef>
#include <cstdint>

namespace qilin::iso9660 {

// The caller bounds available bytes to the current logical sector.
inline bool valid_directory_record(const uint8_t* record, std::size_t available) {
    if (available == 0) return false;
    const std::size_t length = record[0];
    if (length < 34 || length > available || length % 2 != 0) return false;
    const std::size_t identifier_length = record[32];
    if (identifier_length == 0 || 33 + identifier_length > length) return false;
    // An even-length identifier is followed by a zero padding byte.
    return identifier_length % 2 != 0 ||
           (33 + identifier_length < length && record[33 + identifier_length] == 0);
}

// The primary volume descriptor reserves exactly 34 bytes for the root.
inline bool valid_root_record(const uint8_t* root) {
    constexpr uint8_t directory = 0x02, associated = 0x04, multi_extent = 0x80;
    return root[0] == 34 && (root[25] & (directory | associated | multi_extent)) == directory &&
           root[26] == 0 && root[27] == 0 && root[32] == 1 && root[33] == 0;
}

}  // namespace qilin::iso9660
