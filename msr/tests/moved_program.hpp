// The player's own MSR.BIN made into another build of itself, for the tests (never kept or given
// away): space put in between its functions, so that everything past it has another address, and
// some functions given other registers. It does the same and is a program that runs, as another
// region's would be: what the finders (msr/recomp/game_places.hpp) are for.
#pragma once

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <map>
#include <set>
#include <span>
#include <vector>

#include "signatures.hpp"

namespace msr::tests {

struct MovedProgram {
    std::vector<uint8_t> bytes;
    std::vector<uint32_t> functions;       // their new starts, sorted
    std::map<uint32_t, uint32_t> places;   // where space was put in: how much has been by then
    uint32_t moved(uint32_t a) const {     // an old address's new one
        const auto it = places.upper_bound(a);
        return it == places.begin() ? a : a + std::prev(it)->second;
    }
};

// `gaps`: about where (the next place between two functions with their literals is taken), and how
// many bytes (a multiple of 32). `swapped`: functions that get r12 and r13 the other way round.
inline MovedProgram move_program(std::span<const uint8_t> program, uint32_t base, std::span<const uint32_t> functions,
                                 const std::map<uint32_t, uint32_t>& gaps, std::span<const uint32_t> swapped) {
    std::vector<uint8_t> old(program.begin(), program.end());
    const auto u16 = [&](uint32_t a) { return static_cast<uint16_t>(old[a - base] | old[a - base + 1] << 8); };
    const auto inside = [&](uint32_t a, uint32_t n) { return a >= base && a - base + n <= old.size(); };
    // Every instruction a function reaches, and what lies between an instruction and its literal.
    std::set<uint32_t> code, words, halves;
    std::vector<std::pair<uint32_t, uint32_t>> held;
    for (const uint32_t f : functions)
        for (const uint32_t pc : signature(program, base, f, functions).insns) code.insert(pc);
    for (const uint32_t pc : code) {
        const uint16_t w = u16(pc);
        uint32_t at = 0;
        if (w >> 12 == 0xD || w >> 8 == 0xC7) at = (pc & ~3u) + 4 + (w & 0xFFu) * 4;
        else if (w >> 12 == 0x9) at = pc + 4 + (w & 0xFFu) * 2;
        else if (w >> 12 == 0x8 && ((w >> 8) & 9u) == 9u) at = pc + 4 + static_cast<uint32_t>(static_cast<int8_t>(w & 0xFFu) * 2);
        else continue;
        if (w >> 12 == 0xD && inside(at, 4)) words.insert(at);
        if (w >> 12 == 0x9 && inside(at, 2)) halves.insert(at);
        held.emplace_back(std::min(pc, at), std::max(pc, at) + 4);
    }
    MovedProgram out;
    uint32_t sum = 0;
    for (const auto& [about, bytes] : gaps) {
        for (const uint32_t f : functions) {
            if (f < about || f % 4 || out.places.contains(f)) continue;
            if (code.contains(f - 2) && (u16(f - 2) >> 12) != 0 && !code.contains(f - 4)) continue;
            if (std::ranges::any_of(held, [&](const auto& h) { return h.first < f && h.second > f; })) continue;
            // (Nothing runs on into it: the instructions before it end.)
            if (code.contains(f - 2)) {
                const uint16_t before = code.contains(f - 4) ? u16(f - 4) : 0;
                if (before != 0x000B && (before & 0xF0FFu) != 0x402B && (before & 0xF000u) != 0xA000u) continue;
            }
            out.places.emplace(f, sum += bytes);
            break;
        }
    }
    for (const uint32_t f : swapped)
        for (const uint32_t pc : signature(program, base, f, functions).insns) {
            uint16_t w = u16(pc);
            const unsigned top = w >> 12, low = w & 15u;
            const auto other = [](unsigned r) { return r == 12 ? 13u : r == 13 ? 12u : r; };
            const bool n = (top >= 1 && top <= 7) || top == 9 || top == 0xD || top == 0xE || (top == 0 && low >= 2 && low != 8 && low != 9 && low != 0xB) ||
                           (top == 0xF && (low == 7 || low == 10 || low == 11)) || (w & 0xF0FFu) == 0x0029u;
            const bool m = (top >= 1 && top <= 3) || top == 5 || top == 6 || (top == 0 && ((low >= 4 && low <= 7) || low >= 0xC)) ||
                           (top == 4 && (low == 0xC || low == 0xD || low == 0xF)) || (top == 8 && ((w >> 8) & 0xBu) < 2u) ||
                           (top == 0xF && (low == 6 || low == 8 || low == 9));
            if (n) w = static_cast<uint16_t>((w & 0xF0FFu) | other((w >> 8) & 15u) << 8);
            if (m) w = static_cast<uint16_t>((w & 0xFF0Fu) | other((w >> 4) & 15u) << 4);
            old[pc - base] = static_cast<uint8_t>(w), old[pc - base + 1] = static_cast<uint8_t>(w >> 8);
        }
    // Addresses: every literal, and every other word that isn't code; then the branches and calls.
    const auto put32 = [&](uint32_t a, uint32_t v) { for (unsigned k = 0; k < 4; ++k) old[a - base + k] = static_cast<uint8_t>(v >> (8 * k)); };
    for (uint32_t a = base; inside(a, 4); a += 4) {
        if (!words.contains(a) && (code.contains(a) || code.contains(a + 2) || halves.contains(a) || halves.contains(a + 2))) continue;
        const uint32_t v = uint32_t{u16(a)} | uint32_t{u16(a + 2)} << 16;
        if (v >= base && v < 0x8C800000u) put32(a, out.moved(v));
    }
    for (const uint32_t pc : code) {
        const uint16_t w = u16(pc);
        if (w >> 12 != 0xA && w >> 12 != 0xB) continue;
        const int32_t by = static_cast<int16_t>(w << 4) >> 4;
        const uint32_t target = pc + 4 + static_cast<uint32_t>(by * 2);
        const auto now = static_cast<uint16_t>((w & 0xF000u) | ((out.moved(target) - out.moved(pc) - 4) / 2 & 0xFFFu));
        old[pc - base] = static_cast<uint8_t>(now), old[pc - base + 1] = static_cast<uint8_t>(now >> 8);
    }
    uint32_t from = base;
    for (const auto& [at, total] : out.places) {
        out.bytes.insert(out.bytes.end(), old.begin() + (from - base), old.begin() + (at - base));
        for (uint32_t n = total - (at == out.places.begin()->first ? 0 : std::prev(out.places.find(at))->second); n; n -= 2)
            out.bytes.push_back(0x09), out.bytes.push_back(0x00);  // nops
        from = at;
    }
    out.bytes.insert(out.bytes.end(), old.begin() + (from - base), old.end());
    for (const uint32_t f : functions) out.functions.push_back(out.moved(f));
    return out;
}

}  // namespace msr::tests
