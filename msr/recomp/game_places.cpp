// The places found by their shape (game_places.hpp): the frame-rate setters, and an unchecked
// build's launcher and settings queries. The known build's row in known_builds.cpp is checked
// against these (msr/src/game_tests.inc).
//
// Runtime code: no std::format.
#include "game_places.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>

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

namespace {

// How a function uses the words its literals name (mov.l @(disp,PC),Rn): the next instruction
// that reads Rn, before anything else writes it, within a few instructions.
enum class Use { None, StoreByte, LoadByte, LoadWord, StoreWord, Call };
struct LiteralUse {
    uint32_t value;
    Use use;
};

// The instructions' classes that write Rn (bits 8-11) and so end what a literal load put there.
bool writes_rn(uint16_t w) {
    switch (w >> 12) {
        case 0x3: case 0x6: case 0x7: case 0x9: case 0xD: case 0xE: return true;
        default: return false;
    }
}

std::vector<LiteralUse> literal_uses(const Program& p, uint32_t from, uint32_t to) {
    std::vector<LiteralUse> out;
    for (uint32_t pc = from; pc < to && p.has(pc, 2); pc += 2) {
        const uint16_t w = p.u16(pc);
        if ((w & 0xF000u) != 0xD000u) continue;
        const uint32_t at = Program::literal(pc, w);
        if (!p.has(at, 4)) continue;
        const unsigned rn = (w >> 8) & 15u;
        Use use = Use::None;
        for (uint32_t q = pc + 2, k = 0; k < 8 && q < to && p.has(q, 2); q += 2, ++k) {
            const uint16_t v = p.u16(q);
            const unsigned n = (v >> 8) & 15u, m = (v >> 4) & 15u;
            if ((v & 0xF00Fu) == 0x2000u && n == rn) use = Use::StoreByte;       // mov.b Rm,@Rn
            else if ((v & 0xF00Fu) == 0x2002u && n == rn) use = Use::StoreWord;  // mov.l Rm,@Rn
            else if ((v & 0xF00Fu) == 0x6000u && m == rn) use = Use::LoadByte;   // mov.b @Rm,Rn
            else if ((v & 0xF00Fu) == 0x6002u && m == rn) use = Use::LoadWord;   // mov.l @Rm,Rn
            else if ((v & 0xF0FFu) == 0x400Bu && n == rn) use = Use::Call;       // jsr @Rn
            else if (writes_rn(v) && n == rn) break;
            if (use != Use::None) break;
        }
        out.push_back({p.u32(at), use});
    }
    return out;
}

bool has_use(const std::vector<LiteralUse>& uses, uint32_t value, Use use) {
    return std::ranges::any_of(uses, [&](const LiteralUse& u) { return u.value == value && u.use == use; });
}

// The words a function reads through a literal pointer into RAM: candidates for the work area's.
std::vector<uint32_t> loaded_pointers(const std::vector<LiteralUse>& uses) {
    std::vector<uint32_t> out;
    for (const LiteralUse& u : uses)
        if (u.use == Use::LoadWord && u.value >= 0x8C000000u && u.value < 0x8D000000u) out.push_back(u.value);
    return out;
}

constexpr uint32_t kSoundCopy = 0x8C00007Eu, kLanguageCopy = 0x8C00007Du;  // the boot ROM's settings copy
constexpr uint32_t kTransferBuffer = 0x8CFE0000u, kTransferBuffer2 = 0x8CFF0000u;

bool masks_interrupts_early(const Program& p, uint32_t entry) {
    // stc sr,r0; then or #0xF0,r0; then ldc r0,sr, in the first 24 instructions.
    unsigned step = 0;
    for (uint32_t pc = entry, k = 0; k < 24 && p.has(pc, 2); pc += 2, ++k) {
        const uint16_t w = p.u16(pc);
        if (step == 0 && w == 0x0002u) step = 1;
        else if (step == 1 && w == 0xCBF0u) step = 2;
        else if (step == 2 && w == 0x400Eu) return true;
    }
    return false;
}

}  // namespace

GamePlaces find_unchecked_places(std::span<const uint8_t> program, uint32_t base, std::span<const uint32_t> functions) {
    const Program p{program, base};
    GamePlaces found;
    unsigned launchers = 0, setters = 0, sound_queries = 0, language_queries = 0;
    uint32_t set_area = 0, sound_area = 0, language_area = 0;
    // A query's work area: the one RAM pointer it reads through a literal (several: none known).
    const auto only_pointer = [](const std::vector<LiteralUse>& uses) -> uint32_t {
        std::vector<uint32_t> ptrs = loaded_pointers(uses);
        std::ranges::sort(ptrs);
        const auto [first, last] = std::ranges::unique(ptrs);
        ptrs.erase(first, last);
        return ptrs.size() == 1 ? ptrs[0] : 0;
    };
    for (size_t i = 0; i < functions.size(); ++i) {
        const uint32_t entry = functions[i];
        if (!p.has(entry, 2)) continue;
        // To the next function, at most 4 KB.
        const uint32_t to = i + 1 < functions.size() ? std::min(functions[i + 1], entry + 0x1000u) : entry + 0x1000u;
        const std::vector<LiteralUse> uses = literal_uses(p, entry, to);
        const auto names = [&](uint32_t v) { return std::ranges::any_of(uses, [&](const LiteralUse& u) { return u.value == v; }); };
        if (names(kTransferBuffer) && names(kTransferBuffer2) && masks_interrupts_early(p, entry)) {
            found.start_program = entry;
            ++launchers;
        }
        if (has_use(uses, kSoundCopy, Use::StoreByte)) {
            found.set_sound_mode = entry, set_area = only_pointer(uses);
            ++setters;
        } else if (has_use(uses, kSoundCopy, Use::LoadByte)) {
            found.get_sound_mode = entry, sound_area = only_pointer(uses);
            ++sound_queries;
        }
        if (has_use(uses, kLanguageCopy, Use::LoadByte)) {
            found.get_language = entry, language_area = only_pointer(uses);
            ++language_queries;
        }
    }
    if (launchers != 1) found.start_program = 0;
    if (setters == 1 && sound_queries == 1 && language_queries == 1 && set_area && set_area == sound_area &&
        set_area == language_area) {
        found.settings_work_area = set_area;
    } else {
        found.set_sound_mode = found.get_sound_mode = found.get_language = 0;
    }
    // The argument block: `\manifest.bin`, its NUL, then zeros to 512 bytes, word-aligned and
    // named by exactly one literal word in the program; exactly one such block.
    static constexpr char kName[] = "\\manifest.bin";
    constexpr size_t kBlock = 512;
    unsigned blocks = 0;
    for (size_t at = 0; at + kBlock <= program.size(); at += 4) {
        if (std::memcmp(program.data() + at, kName, sizeof kName) != 0) continue;
        if (!std::all_of(program.begin() + static_cast<std::ptrdiff_t>(at + sizeof kName),
                         program.begin() + static_cast<std::ptrdiff_t>(at + kBlock), [](uint8_t b) { return b == 0; }))
            continue;
        const uint32_t address = base + static_cast<uint32_t>(at);
        unsigned named = 0;
        for (size_t w = 0; w + 4 <= program.size(); w += 4)
            if (p.u32(base + static_cast<uint32_t>(w)) == address) ++named;
        if (named != 1) continue;
        found.argument_block = address;
        ++blocks;
    }
    if (blocks != 1) found.argument_block = 0;
    return found;
}

std::vector<uint32_t> unchecked_replaced(const GamePlaces& found) {
    std::vector<uint32_t> out;
    if (found.start_program && found.argument_block) out.push_back(found.start_program);
    if (found.settings_work_area) out.insert(out.end(), {found.get_language, found.get_sound_mode, found.set_sound_mode});
    std::ranges::sort(out);
    return out;
}

}  // namespace msr
