// Saves from elsewhere put onto the memory card: a .vms with its .vmi, or a .dci, the forms saves are passed on in.
//
// The card's file system is the Visual Memory's (Sega's specification, cited by title): a directory of 32-byte
// entries (the kind, the copy protection, the first block, twelve letters of name, the date in BCD, the size in
// blocks, where its header is), and a table with each block's next. A file's blocks are taken from the highest
// free one down, as the console does.
//
// Runtime code: no std::format.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dreamcast::card {

constexpr size_t kBlock = 512, kCard = 256 * kBlock;

struct Save {
    std::array<uint8_t, 32> entry{};  // as the directory has it; its first block isn't set yet
    std::vector<uint8_t> data;        // whole blocks
    std::string name() const {
        std::string out(reinterpret_cast<const char*>(entry.data()) + 4, 12);
        while (!out.empty() && (out.back() == ' ' || out.back() == '\0')) out.pop_back();
        return out;
    }
};

inline uint16_t word(const uint8_t* at) { return static_cast<uint16_t>(at[0] | at[1] << 8); }
inline void set_word(uint8_t* at, uint16_t v) { at[0] = static_cast<uint8_t>(v), at[1] = static_cast<uint8_t>(v >> 8); }

// A .dci: the directory's entry, then the blocks with the bytes of every four the other way round.
inline std::optional<Save> from_dci(std::span<const uint8_t> file) {
    if (file.size() < 32 + kBlock || (file.size() - 32) % kBlock != 0) return std::nullopt;
    Save s;
    std::copy_n(file.begin(), 32, s.entry.begin());
    s.data.assign(file.begin() + 32, file.end());
    for (size_t i = 0; i + 4 <= s.data.size(); i += 4) std::reverse(s.data.begin() + static_cast<ptrdiff_t>(i), s.data.begin() + static_cast<ptrdiff_t>(i) + 4);
    set_word(&s.entry[24], static_cast<uint16_t>(s.data.size() / kBlock));
    return s;
}

// A .vms (the blocks as they are) and its .vmi (108 bytes: a checksum, two texts of 32, the date, the version and
// the number, the .vms file's name, the name on the card at 0x58, the kind at 0x64, the size at 0x68).
inline std::optional<Save> from_vms(std::span<const uint8_t> vms, std::span<const uint8_t> vmi) {
    if (vmi.size() < 108 || vms.empty() || vms.size() > kCard) return std::nullopt;
    Save s;
    const uint16_t kind = word(&vmi[0x64]), year = word(&vmi[0x44]);
    s.entry[0] = (kind & 1u) ? 0xCC : 0x33;
    s.entry[1] = (kind & 2u) ? 0xFF : 0x00;
    std::copy_n(vmi.begin() + 0x58, 12, s.entry.begin() + 4);
    const auto bcd = [](unsigned v) { return static_cast<uint8_t>((v / 10 % 10) << 4 | v % 10); };
    s.entry[16] = bcd(year / 100u), s.entry[17] = bcd(year % 100u);
    for (size_t i = 0; i < 5; ++i) s.entry[18 + i] = bcd(vmi[0x46 + i]);
    s.entry[23] = static_cast<uint8_t>((vmi[0x4B] + 6) % 7);  // (Sunday 0 there, Monday 0 on the card)
    s.data.assign(vms.begin(), vms.end());
    s.data.resize((s.data.size() + kBlock - 1) / kBlock * kBlock);
    set_word(&s.entry[24], static_cast<uint16_t>(s.data.size() / kBlock));
    return s;
}

// Puts it on the card, in the place of one of the same name. Empty: done; else why not, and the card is as it was.
inline std::string put(std::span<uint8_t> card, const Save& save) {
    if (card.size() != kCard) return "the card isn't 128 KB";
    if (save.entry[0] != 0x33) return "it isn't a game's save (a game for the Visual Memory itself has to be put on a real one)";
    if (save.name().empty()) return "it has no name";
    const uint8_t* const root = &card[255 * kBlock];
    const unsigned fat = word(root + 0x46), directory = word(root + 0x4A), length = word(root + 0x4C), users = word(root + 0x50);
    if (fat >= 256 || directory >= 256 || length == 0 || length > directory + 1 || users == 0 || users > 241) return "the card isn't formatted";
    std::vector<uint8_t> now(card.begin(), card.end());
    uint8_t* const table = &now[fat * kBlock];
    const auto entry_at = [&](size_t i) { return &now[(directory - i / 16) * kBlock + i % 16 * 32]; };
    uint8_t* place = nullptr;
    for (size_t i = 0; i < size_t{length} * 16; ++i) {
        uint8_t* const e = entry_at(i);
        if (e[0] == 0) {
            if (!place) place = e;
        } else if (std::memcmp(e + 4, &save.entry[4], 12) == 0) {  // the one it takes the place of: its blocks are free again
            for (unsigned b = word(e + 2), n = 0; b < users && n < 256; ++n) {
                const unsigned next = word(table + 2 * b);
                set_word(table + 2 * b, 0xFFFC);
                b = next;
            }
            std::memset(e, 0, 32);
            place = e;
        }
    }
    if (!place) return "the card's directory is full";
    const size_t needed = save.data.size() / kBlock;
    std::vector<unsigned> blocks;
    for (unsigned b = users; b > 0 && blocks.size() < needed; --b)
        if (word(table + 2 * (b - 1)) == 0xFFFC) blocks.push_back(b - 1);
    if (needed == 0 || blocks.size() < needed) return "the card hasn't " + std::to_string(needed) + " blocks free";
    for (size_t i = 0; i < needed; ++i) {
        std::memcpy(&now[blocks[i] * kBlock], &save.data[i * kBlock], kBlock);
        set_word(table + 2 * blocks[i], i + 1 < needed ? static_cast<uint16_t>(blocks[i + 1]) : uint16_t{0xFFFA});
    }
    std::memcpy(place, save.entry.data(), 32);
    set_word(place + 2, static_cast<uint16_t>(blocks[0]));
    std::copy(now.begin(), now.end(), card.begin());
    return {};
}

// The games' saves on the card, each with its blocks in order; one whose chain of blocks is broken is left out.
inline std::vector<Save> saves(std::span<const uint8_t> card) {
    std::vector<Save> out;
    if (card.size() != kCard) return out;
    const uint8_t* const root = &card[255 * kBlock];
    const unsigned fat = word(root + 0x46), directory = word(root + 0x4A), length = word(root + 0x4C);
    if (fat >= 256 || directory >= 256 || length == 0 || length > directory + 1) return out;
    for (size_t i = 0; i < size_t{length} * 16; ++i) {
        const uint8_t* const e = &card[(directory - i / 16) * kBlock + i % 16 * 32];
        const size_t blocks = word(e + 24);
        if (e[0] != 0x33 || blocks == 0 || blocks > 241) continue;
        Save s;
        std::copy_n(e, 32, s.entry.begin());
        unsigned b = word(e + 2);
        for (; b < 256 && s.data.size() < blocks * kBlock; b = word(&card[fat * kBlock + 2 * b]))
            s.data.insert(s.data.end(), &card[b * kBlock], &card[b * kBlock] + kBlock);
        if (s.data.size() == blocks * kBlock && b == 0xFFFA) out.push_back(std::move(s));
    }
    return out;
}

// What from_dci reads.
inline std::vector<uint8_t> to_dci(const Save& save) {
    std::vector<uint8_t> out(save.entry.begin(), save.entry.end());
    out.insert(out.end(), save.data.begin(), save.data.end());
    for (size_t i = 32; i + 4 <= out.size(); i += 4) std::reverse(out.begin() + static_cast<ptrdiff_t>(i), out.begin() + static_cast<ptrdiff_t>(i) + 4);
    return out;
}

// A name any file system takes, the save's place before it: two saves' names may differ only in what it can't have.
inline std::string file_name(const Save& save, size_t place) {
    std::string name = save.name();
    for (char& ch : name)
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-')) ch = '_';
    return std::to_string(place + 1) + "-" + name + ".dci";
}

}  // namespace dreamcast::card
