// Functions recognised by what they do, wherever a build of the game has them: what lets another
// region's disc (an unchecked build: game_places.hpp) have the port's own parts.
//
// A function is walked from its entry as the processor would go, each branch followed, and every
// instruction goes into a hash in the order it is met: so where the function lies, how its
// literals are laid out and how far its branches reach make no difference. What the program's
// layout decides is left out of the hash and kept beside it, in order: its references, the
// addresses in main memory it names (a literal, a bsr's or a tail call's target). Everything
// else is in the hash: each instruction, each number, each offset into a structure, each
// hardware register, and which references are the same as which. Two builds' functions with the
// same hash do the same, and their references correspond one by one.
//
// Registers a compiler is free to choose (r1 to r3, r8 to r14) are numbered as they are met, so
// another choice of them gives the same hash; `exact` is the hash with the registers as they are
// and each instruction's distance from the entry, for natives that leave what the lifted code
// would (its registers, its return addresses).
//
// Runtime code: no std::format.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace msr {

struct Signature {
    uint64_t hash = 0;              // 0: not a function that could be followed to its end
    uint64_t exact = 0;
    std::vector<uint32_t> refs;     // the addresses named, in order met, repeated ones too
    std::vector<uint32_t> insns;    // the instructions, in order met
    bool has_switch = false;        // ends in a jump worked out as it runs: what follows isn't in the hash
};

// `functions`: the starts of the program's functions, sorted (a branch to another's start is a
// tail call, a reference, and isn't followed).
Signature signature(std::span<const uint8_t> program, uint32_t base, uint32_t entry, std::span<const uint32_t> functions);

// One function of the known build, and the places it gives away: which reference (`index` into
// Signature::refs), or which instruction (into Signature::insns), is which known address.
struct AnchorPlace {
    uint16_t index;
    bool instruction;
    uint32_t known;
};
struct Anchor {
    uint32_t known;  // the function's address in the known build
    uint64_t hash, exact;
    std::span<const AnchorPlace> places;
};
std::span<const Anchor> anchors();  // signatures.inc, made by tools/place_signatures.cpp

// Where another program has the known build's places.
class Correspondence {
public:
    Correspondence(std::span<const uint8_t> program, uint32_t base, std::span<const uint32_t> functions,
                   std::span<const Anchor> anchors);
    // The address a known one has in this program; 0 if nothing names it, or two disagree.
    uint32_t at(uint32_t known) const;
    // A function's, only where the function there does the same as the known one (`exactly`: with
    // the same registers and layout too).
    uint32_t function(uint32_t known, bool exactly = false) const;
    size_t matched() const { return matched_; }  // anchors found, each exactly once

private:
    struct Place {
        uint32_t known, found;
        bool agreed;
    };
    struct Body {
        uint32_t known, found;
        bool exact;
    };
    std::vector<Place> places_;  // sorted by known
    std::vector<Body> bodies_;
    size_t matched_ = 0;
};

}  // namespace msr
