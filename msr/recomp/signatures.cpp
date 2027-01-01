// Functions recognised by what they do (signatures.hpp).
//
// Runtime code: no std::format.
#include "signatures.hpp"

#include <algorithm>
#include <array>
#include <unordered_map>

namespace msr {

namespace {

constexpr uint32_t kProgramBase = 0x8C010000u, kRamEnd = 0x8D000000u;  // (below it: the boot ROM's, the same in every build)
constexpr size_t kMostInstructions = 8192;

struct Image {
    std::span<const uint8_t> bytes;
    uint32_t base;
    bool has(uint32_t a, uint32_t n) const { return a >= base && a - base <= bytes.size() && n <= bytes.size() - (a - base); }
    uint16_t u16(uint32_t a) const {
        const uint8_t* p = bytes.data() + (a - base);
        return static_cast<uint16_t>(p[0] | p[1] << 8);
    }
    uint32_t u32(uint32_t a) const { return u16(a) | uint32_t{u16(a + 2)} << 16; }
};

// Which of an instruction's two register fields (bits 8 to 11, bits 4 to 7) name a general register.
struct RegisterFields {
    bool n = false, m = false;
};
RegisterFields register_fields(uint16_t w) {
    const unsigned low = w & 15u;
    switch (w >> 12) {
    case 0x0:
        switch (low) {
        case 0x2: case 0x3: case 0xA: return {true, false};                    // stc, bsrf/braf/pref/..., sts
        case 0x4: case 0x5: case 0x6: case 0x7: case 0xC: case 0xD: case 0xE: case 0xF: return {true, true};
        case 0x9: return {((w >> 4) & 15u) == 2u, false};                      // movt
        default: return {};
        }
    case 0x1: case 0x2: case 0x3: case 0x5: case 0x6: return {true, true};
    case 0x4: return {true, low >= 0xC && low != 0xE};                         // shad, shld, mac.w
    case 0x7: case 0x9: case 0xD: case 0xE: return {true, false};
    case 0x8: {
        const unsigned kind = (w >> 8) & 15u;                                  // mov.b/w with a displacement, r0
        return {false, kind == 0 || kind == 1 || kind == 4 || kind == 5};
    }
    case 0xF:
        switch (low) {
        case 0x6: case 0x8: case 0x9: return {false, true};                    // fmov from memory
        case 0x7: case 0xA: case 0xB: return {true, false};                    // fmov to memory
        default: return {};
        }
    default: return {};
    }
}

class Hash {
public:
    void add(uint64_t v) {
        for (int i = 0; i < 8; ++i) h_ = (h_ ^ (v >> (8 * i) & 0xFFu)) * 1099511628211ull;
    }
    uint64_t value() const { return h_ ? h_ : 1; }

private:
    uint64_t h_ = 14695981039346656037ull;
};

// Registers numbered as they are met, within each of the two sets a compiler chooses from.
class Registers {
public:
    unsigned of(unsigned r) {
        if (r == 0 || r == 15 || (r >= 4 && r <= 7)) return r;
        if (!name_[r]) name_[r] = static_cast<uint8_t>(r < 4 ? 0x10 + ++scratch_ : 0x20 + ++kept_);
        return name_[r];
    }

private:
    std::array<uint8_t, 16> name_{};
    uint8_t scratch_ = 0, kept_ = 0;
};

}  // namespace

Signature signature(std::span<const uint8_t> program, uint32_t base, uint32_t entry, std::span<const uint32_t> functions) {
    const Image image{program, base};
    Signature s;
    Hash hash, exact;
    Registers registers;
    std::unordered_map<uint32_t, uint32_t> met;  // an instruction's address: its number
    std::vector<uint32_t> ahead{entry};          // branches' targets still to follow
    bool whole = true;

    const auto both = [&](uint64_t v) { hash.add(v), exact.add(v); };
    const auto reference = [&](uint32_t address) {
        const auto first = std::ranges::find(s.refs, address);
        both(0x200000000ull | static_cast<uint64_t>(first - s.refs.begin()));
        s.refs.push_back(address);
    };
    // One instruction into the hashes (its branch, if it is one, is the caller's).
    const auto take = [&](uint32_t pc) {
        const uint16_t w = image.u16(pc);
        met.emplace(pc, static_cast<uint32_t>(s.insns.size()));
        s.insns.push_back(pc);
        exact.add(pc - entry);
        const unsigned top = w >> 12;
        const bool code_relative = top == 0xA || top == 0xB || top == 0x9 || top == 0xD || (w >> 8) == 0xC7 ||
                                   (top == 0x8 && ((w >> 8) & 0x9u) == 0x9u);  // (89, 8B, 8D, 8F)
        uint32_t plain = w;
        if (top == 0xA || top == 0xB) plain = w & 0xF000u;
        else if (code_relative) plain = w & 0xFF00u;
        exact.add(plain);
        const RegisterFields fields = register_fields(w);
        uint64_t neutral = plain;
        if (fields.n) neutral = (neutral & ~0x0F00ull) | uint64_t{registers.of((w >> 8) & 15u)} << 32;
        if (fields.m) neutral = (neutral & ~0x00F0ull) | uint64_t{registers.of((w >> 4) & 15u)} << 40;
        hash.add(neutral);
        if (top == 0x9) {  // mov.w @(disp,PC),Rn: a number
            const uint32_t at = pc + 4 + (w & 0xFFu) * 2;
            if (!image.has(at, 2)) whole = false;
            else both(0x300000000ull | image.u16(at));
        } else if (top == 0xD) {  // mov.l @(disp,PC),Rn: a number, or an address in main memory
            const uint32_t at = (pc & ~3u) + 4 + (w & 0xFFu) * 4;
            if (!image.has(at, 4)) whole = false;
            else if (const uint32_t v = image.u32(at); v >= kProgramBase && v < kRamEnd) reference(v);
            else both(0x400000000ull | v);
        } else if ((w >> 8) == 0xC7) {  // mova
            reference((pc & ~3u) + 4 + (w & 0xFFu) * 4);
        }
    };

    while (!ahead.empty() && whole) {
        uint32_t pc = ahead.back();
        ahead.pop_back();
        both(0x500000000ull);
        for (;;) {
            if (!image.has(pc, 4) || s.insns.size() >= kMostInstructions) {
                whole = false;
                break;
            }
            if (const auto before = met.find(pc); before != met.end()) {
                both(0x600000000ull | before->second);
                break;
            }
            const uint16_t w = image.u16(pc);
            take(pc);
            const unsigned top = w >> 12, kind = w >> 8;
            const auto slot = [&] {
                if (!met.contains(pc + 2)) take(pc + 2);
            };
            if (kind == 0x89 || kind == 0x8B || kind == 0x8D || kind == 0x8F) {
                ahead.push_back(pc + 4 + static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(w & 0xFFu)) * 2));
                if (kind >= 0x8D) slot(), pc += 4;
                else pc += 2;
            } else if (top == 0xA || top == 0xB) {
                const uint32_t target = pc + 4 + static_cast<uint32_t>((static_cast<int32_t>(w << 20) >> 20) * 2);
                slot();
                if (top == 0xB) {
                    reference(target);
                    pc += 4;
                } else if (target != entry && std::ranges::binary_search(functions, target)) {
                    reference(target);  // a tail call
                    break;
                } else {
                    pc = target;
                }
            } else if (w == 0x000B || w == 0x002B || (w & 0xF0FFu) == 0x402B) {  // rts, rte, jmp
                slot();
                break;
            } else if ((w & 0xF0FFu) == 0x0023) {  // braf: a switch
                slot();
                s.has_switch = true;
                break;
            } else if ((w & 0xF0FFu) == 0x400B || (w & 0xF0FFu) == 0x0003) {  // jsr, bsrf
                slot();
                pc += 4;
            } else {
                pc += 2;
            }
        }
    }
    if (whole) s.hash = hash.value(), s.exact = exact.value();
    return s;
}

Correspondence::Correspondence(std::span<const uint8_t> program, uint32_t base, std::span<const uint32_t> functions,
                               std::span<const Anchor> anchors) {
    struct Found {
        uint32_t entry = 0;
        unsigned times = 0;
        Signature signature;
    };
    std::unordered_map<uint64_t, Found> wanted;
    for (const Anchor& a : anchors) wanted.try_emplace(a.hash);
    // Every function that matches an anchor, those met twice too: a place names which of them.
    std::unordered_map<uint32_t, std::pair<uint64_t, uint64_t>> bodies;
    for (const uint32_t entry : functions) {
        Signature s = signature(program, base, entry, functions);
        const auto it = s.hash ? wanted.find(s.hash) : wanted.end();
        if (it == wanted.end()) continue;
        bodies.emplace(entry, std::pair{s.hash, s.exact});
        if (++it->second.times == 1) it->second.entry = entry, it->second.signature = std::move(s);
    }
    std::unordered_map<uint64_t, unsigned> alike;  // the anchors themselves, in the known build
    for (const Anchor& a : anchors) ++alike[a.hash];

    const auto name = [&](uint32_t known, uint32_t found) {
        const auto it = std::ranges::find(places_, known, &Place::known);
        if (it == places_.end()) places_.push_back({known, found, true});
        else if (it->found != found) it->agreed = false;
    };
    for (const Anchor& a : anchors) {
        const Found& f = wanted.at(a.hash);
        if (f.times != 1 || alike.at(a.hash) != 1) continue;
        ++matched_;
        name(a.known, f.entry);
        for (const AnchorPlace& p : a.places) {
            const std::vector<uint32_t>& list = p.instruction ? f.signature.insns : f.signature.refs;
            if (p.index < list.size()) name(p.known, list[p.index]);
        }
    }
    // Two known places at one found address: one of them is wrong, and which isn't known.
    for (Place& p : places_)
        for (Place& q : places_)
            if (p.known != q.known && p.found == q.found) p.agreed = q.agreed = false;
    std::ranges::sort(places_, {}, &Place::known);
    for (const Anchor& a : anchors) {
        const uint32_t found = at(a.known);
        const auto body = bodies.find(found);
        if (found && body != bodies.end() && body->second.first == a.hash)
            bodies_.push_back({a.known, found, body->second.second == a.exact});
    }
}

uint32_t Correspondence::at(uint32_t known) const {
    const auto it = std::ranges::lower_bound(places_, known, {}, &Place::known);
    return it != places_.end() && it->known == known && it->agreed ? it->found : 0;
}

uint32_t Correspondence::function(uint32_t known, bool exactly) const {
    const auto it = std::ranges::find(bodies_, known, &Body::known);
    return it != bodies_.end() && (it->exact || !exactly) ? it->found : 0;
}

}  // namespace msr
