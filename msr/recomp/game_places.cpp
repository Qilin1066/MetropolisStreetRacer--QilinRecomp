// The frame-rate places found by their shape (game_places.hpp). The known build's row in
// known_builds.cpp is checked against these (msr/tests/game_places_test.cpp).
//
// Runtime code: no std::format.
#include "game_places.hpp"

#include <array>
#include <cstddef>

namespace msr {

namespace {

// A program's halfwords and words at guest addresses: 0 outside it.
struct Program {
    std::span<const uint8_t> bytes;
    uint32_t base;
    bool has(uint32_t a, uint32_t n) const { return a >= base && a - base <= bytes.size() && n <= bytes.size() - (a - base); }
    uint16_t u16(uint32_t a) const {
        if (!has(a, 2)) return 0;
        const uint8_t* p = bytes.data() + (a - base);
        return static_cast<uint16_t>(p[0] | p[1] << 8);
    }
    uint32_t u32(uint32_t a) const {
        if (!has(a, 4)) return 0;
        const uint8_t* p = bytes.data() + (a - base);
        return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
    }
    // mov.l @(disp,PC),Rn's literal's address.
    static uint32_t literal(uint32_t pc, uint16_t w) { return ((pc & ~3u) + 4u) + (w & 0xFFu) * 4u; }
};

// What a setter does, worked out from its instructions with no state but its own: each register
// a known number (a literal, an immediate) or not; each float register a known 1 or 2, a float
// loaded from a known address, that divided by a known number, or not.
struct Setter {
    uint32_t blanks = 0, blanks_at = 0;          // the word stored: its value and address
    uint32_t refresh = 0, rate_at = 0;           // the float read, and where the quotient is stored
    bool ok = false;
};

Setter run_setter(const Program& p, uint32_t entry) {
    struct Reg {
        bool known = false;
        uint32_t v = 0;
    };
    struct FReg {
        enum Kind { Unknown, Constant, Loaded, Quotient } kind = Unknown;
        float constant = 0;
        uint32_t from = 0;  // Loaded, Quotient: the float's address
        float divisor = 0;  // Quotient
    };
    std::array<Reg, 16> r{};
    std::array<FReg, 16> fr{};
    Setter s;
    unsigned stores = 0, float_stores = 0;
    bool rts = false;  // seen: the next instruction (its delay slot) is the last
    for (uint32_t pc = entry, k = 0; k < 16; pc += 2, ++k) {
        if (!p.has(pc, 2)) return {};
        const uint16_t w = p.u16(pc);
        const unsigned n = (w >> 8) & 15u, m = (w >> 4) & 15u;
        if ((w & 0xF000u) == 0xD000u) {  // mov.l @(disp,PC),Rn
            const uint32_t at = Program::literal(pc, w);
            if (!p.has(at, 4)) return {};
            r[n] = {true, p.u32(at)};
        } else if ((w & 0xF000u) == 0xE000u) {  // mov #imm,Rn
            r[n] = {true, static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(w & 0xFFu)))};
        } else if ((w & 0xF000u) == 0x7000u) {  // add #imm,Rn
            if (r[n].known) r[n].v += static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(w & 0xFFu)));
        } else if ((w & 0xF00Fu) == 0x2002u) {  // mov.l Rm,@Rn
            if (!r[n].known || !r[m].known) return {};
            s.blanks = r[m].v, s.blanks_at = r[n].v;
            ++stores;
        } else if ((w & 0xF0FFu) == 0xF09Du) {  // fldi1 FRn
            fr[n] = {FReg::Constant, 1.0f};
        } else if ((w & 0xF00Fu) == 0xF000u) {  // fadd FRm,FRn
            if (fr[n].kind != FReg::Constant || fr[m].kind != FReg::Constant) return {};
            fr[n].constant += fr[m].constant;
        } else if ((w & 0xF00Fu) == 0xF006u) {  // fmov.s @(R0,Rm),FRn
            if (!r[0].known || !r[m].known) return {};
            fr[n] = {FReg::Loaded, 0, r[0].v + r[m].v};
        } else if ((w & 0xF00Fu) == 0xF003u) {  // fdiv FRm,FRn
            if (fr[n].kind != FReg::Loaded || fr[m].kind != FReg::Constant) return {};
            fr[n] = {FReg::Quotient, 0, fr[n].from, fr[m].constant};
        } else if ((w & 0xF00Fu) == 0xF007u) {  // fmov.s FRm,@(R0,Rn)
            if (!r[0].known || !r[n].known || fr[m].kind != FReg::Quotient) return {};
            s.refresh = fr[m].from, s.rate_at = r[0].v + r[n].v;
            // Pictures a second = the refresh over the blanks stored: the same number.
            if (fr[m].divisor != static_cast<float>(s.blanks)) return {};
            ++float_stores;
        } else if (w == 0x000Bu && !rts) {  // rts
            rts = true;
            continue;
        } else {
            return {};  // anything else: not a setter's shape
        }
        if (rts) break;  // the delay slot done
    }
    if (!rts || stores != 1 || float_stores != 1) return {};
    if (s.blanks != 1 && s.blanks != 2) return {};
    s.ok = true;
    return s;
}

}  // namespace

std::optional<FrameRatePlaces> find_frame_rate(std::span<const uint8_t> program, uint32_t base) {
    const Program p{program, base};
    FrameRatePlaces found;
    unsigned ones = 0, twos = 0;
    for (uint32_t pc = base; p.has(pc, 2); pc += 2) {
        // Cheap test first: a setter starts with a literal load, an fldi1 or a mov #imm.
        const uint16_t w = p.u16(pc);
        if ((w & 0xF000u) != 0xD000u && (w & 0xF0FFu) != 0xF09Du && (w & 0xF000u) != 0xE000u) continue;
        const Setter s = run_setter(p, pc);
        if (!s.ok) continue;
        if (ones + twos && (s.blanks_at != found.blanks_per_picture || s.rate_at != found.pictures_per_second || s.refresh != found.refresh))
            return std::nullopt;  // two setters that disagree: not the shape thought
        found.blanks_per_picture = s.blanks_at, found.pictures_per_second = s.rate_at, found.refresh = s.refresh;
        if (s.blanks == 1) found.every_blank = pc, ++ones;
        else found.every_second_blank = pc, ++twos;
    }
    if (ones != 1 || twos != 1) return std::nullopt;
    return found;
}

std::vector<uint32_t> find_frame_steps(std::span<const uint8_t> program, uint32_t base, uint32_t pictures_per_second) {
    const Program p{program, base};
    std::vector<uint32_t> steps;
    for (uint32_t pc = base; p.has(pc, 2); pc += 2) {
        const uint16_t w = p.u16(pc);
        if ((w & 0xF000u) != 0xD000u) continue;
        const uint32_t at = Program::literal(pc, w);
        if (!p.has(at, 4) || p.u32(at) != pictures_per_second) continue;
        // mov.l #pictures_per_second,Rn; then fmov.s @Rn,FRa; fdiv FRx,FRa; fdiv FRa,FRb; ftrc FRb,FPUL.
        const unsigned rn = (w >> 8) & 15u;
        enum { Load, Divide, Into, Trunc } want = Load;
        unsigned fa = 0, fb = 0;
        for (uint32_t q = pc + 2, k = 0; k < 24 && p.has(q, 2); q += 2, ++k) {
            const uint16_t v = p.u16(q);
            const unsigned n = (v >> 8) & 15u, m = (v >> 4) & 15u;
            if (want == Load && (v & 0xF00Fu) == 0xF008u && m == rn) fa = n, want = Divide;
            else if (want == Divide && (v & 0xF00Fu) == 0xF003u && n == fa && m != fa) want = Into;
            else if (want == Into && (v & 0xF00Fu) == 0xF003u && m == fa && n != fa) fb = n, want = Trunc;
            else if (want == Trunc && (v & 0xF0FFu) == 0xF03Du && n == fb) {
                steps.push_back(q);
                break;
            } else if (v == 0x000Bu) {
                break;  // rts: the function ends first
            }
        }
    }
    return steps;
}

}  // namespace msr
