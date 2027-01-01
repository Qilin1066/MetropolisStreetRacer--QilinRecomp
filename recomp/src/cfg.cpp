#include "cfg.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <span>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>

#include "guest_address.hpp"

namespace qilin {

namespace {

using sh4::Insn;
using sh4::Op;

// What is known at one point of a function: for each general register, which
// of its bits are known and their values (a register whose bits are all
// known holds a constant); and the three FPSCR bits that change what
// floating-point instructions mean.
struct State {
    std::array<uint32_t, 16> value{};
    std::array<uint32_t, 16> bits{};   // which bits of `value` are known
    uint8_t fp = 0, fp_known = 0;      // FPSCR.PR, SZ, FR as kFpPr | kFpSz | kFpFr
    uint8_t saved = 0, saved_known = 0;  // the mode `sts.l fpscr,@-r15` last pushed
    bool saved_valid = false;

    bool has(unsigned r) const { return bits[r] == ~0u; }
    void set(unsigned r, uint32_t v) { value[r] = v, bits[r] = ~0u; }
    void set_bits(unsigned r, uint32_t v, uint32_t known) { value[r] = v & known, bits[r] = known; }
    void forget(uint16_t mask) {
        for (unsigned r = 0; r < 16; ++r)
            if (mask >> r & 1) bits[r] = 0;
    }
    bool operator==(const State& o) const {
        for (unsigned r = 0; r < 16; ++r)
            if (bits[r] != o.bits[r] || (value[r] & bits[r]) != (o.value[r] & o.bits[r])) return false;
        return fp_known == o.fp_known && (fp & fp_known) == (o.fp & o.fp_known) && saved_valid == o.saved_valid &&
               (!saved_valid || (saved_known == o.saved_known && (saved & saved_known) == (o.saved & o.saved_known)));
    }
};

// Where two paths join, a bit is known only if both agree on it.
State meet(const State& a, const State& b) {
    State m = a;
    for (unsigned r = 0; r < 16; ++r) {
        m.bits[r] = a.bits[r] & b.bits[r] & ~(a.value[r] ^ b.value[r]);
        m.value[r] = a.value[r] & m.bits[r];
    }
    m.fp_known = static_cast<uint8_t>(a.fp_known & b.fp_known & ~(a.fp ^ b.fp));
    m.fp = static_cast<uint8_t>(a.fp & m.fp_known);
    m.saved_valid = a.saved_valid && b.saved_valid;
    m.saved_known = static_cast<uint8_t>(a.saved_known & b.saved_known & ~(a.saved ^ b.saved));
    m.saved = static_cast<uint8_t>(a.saved & m.saved_known);
    return m;
}

// FPSCR's PR, SZ and FR are bits 19, 20 and 21: kFpPr, kFpSz, kFpFr shifted up.
constexpr unsigned kFpscrShift = 19;


constexpr uint32_t kMaxPadding = 32;  // hand-written library routines are aligned to 32 bytes with nops

bool is_padding_word(uint16_t w) { return w == 0x0000 || w == 0x0009; }

}  // namespace

int fp_required_pr(Op op) {
    switch (op) {
    case Op::fmac: case Op::fipr: case Op::ftrv: case Op::fsca: case Op::fsrra: case Op::fldi0: case Op::fldi1: return 0;
    case Op::fcnvsd: case Op::fcnvds: return 1;
    default: return -1;
    }
}

// Which mode bits an instruction's meaning depends on.
uint8_t fp_needs(const sh4::Insn& in) {
    const sh4::Spec& s = sh4::spec(in.op);
    if (!(s.flags & sh4::kFloat)) return 0;
    uint8_t need = 0;
    if (s.flags & sh4::kFpPrecision) need |= kFpPr;
    if (s.flags & sh4::kFpSize) need |= kFpSz;
    for (const sh4::Opnd o : s.operands) {
        using enum sh4::Opnd;
        if (o == FRn || o == FRm || o == FR0 || o == DRn || o == FVn || o == FVm || o == Xmtrx) need |= kFpFr;
    }
    // These are only defined in one precision, so PR has to be known for them too.
    switch (in.op) {
    case sh4::Op::fmac: case Op::fipr: case Op::ftrv: case Op::fsca: case Op::fsrra: case Op::fldi0: case Op::fldi1:
    case Op::fcnvsd: case Op::fcnvds:
        need |= kFpPr;
        break;
    default: break;
    }
    return need;
}

const char* origin_name(Origin o) {
    switch (o) {
    case Origin::Entry: return "entry";
    case Origin::Call: return "call";
    case Origin::TailCall: return "tail call";
    case Origin::Literal: return "literal pointer";
    case Origin::DataPointer: return "pointer in data";
    case Origin::Gap: return "gap";
    }
    return "?";
}

std::string percent(uint64_t part, uint64_t whole, int decimals) {
    if (whole == 0) return "n/a";
    uint64_t scale = 1;
    for (int i = 0; i < decimals; ++i) scale *= 10;
    const uint64_t scaled = (part * 100 * scale + whole / 2) / whole;
    if (decimals == 0) return std::format("{}%", scaled);
    return std::format("{}.{:0{}}%", scaled / scale, scaled % scale, decimals);
}

Cfg::Cfg(const BootFile& boot, const KnownBuild& build) : Cfg(boot) { build_ = &build, setjmp_ = build.setjmp; }

Cfg::Cfg(const BootFile& boot)
    : boot_(boot), build_(known_build(boot.sha256)),
      setjmp_(build_ ? build_->setjmp : find_setjmp(boot.file_image(), kBootFileAddress)) {
    const std::span<const uint8_t> image = boot.image();
    decoded_.reserve(image.size() / 2);
    for (size_t i = 0; i + 2 <= image.size(); i += 2) decoded_.push_back(sh4::decode(read_le16(image.data() + i)));
}

Insn Cfg::insn(uint32_t a) const {
    if (!in_image(a)) return {};
    return decoded_[(a - boot_.base()) / 2];
}

uint32_t Cfg::bound_of(uint32_t start) const {
    if (build_)
        for (const auto& range : build_->function_ranges)
            if (range.entry == start) return range.end;
    const auto next = starts_.upper_bound(start);
    return next == starts_.end() ? boot_.end() : next->first;
}

bool Cfg::add_start(uint32_t a, Origin o) {
    if (!in_image(a)) return false;
    const auto [it, inserted] = starts_.try_emplace(a, o);
    if (!inserted && o < it->second) it->second = o;  // stronger evidence for a known start
    return inserted;
}

// The Hitachi compiler's switch: see the header.
bool Cfg::resolve_table(uint32_t at, JumpTable& out) const {
    if (at < boot_.base() + 20) return false;
    const Insn load = insn(at - 2), mova = insn(at - 4), copy = insn(at - 6), shift = insn(at - 8);
    if (insn(at).op != Op::braf || insn(at).n() != 0) return false;
    if (load.op != Op::mov_w_load_r0 || load.n() != 0) return false;
    const unsigned index = load.m();
    if (index == 0) return false;
    if (mova.op != Op::mova) return false;
    if (copy.op != Op::mov || copy.m() != 0 || copy.n() != index) return false;
    if (shift.op != Op::shll || shift.n() != 0) return false;
    // The bound check before it, in one of two shapes:
    //   cmp/hs rB,r0 ; bf L ; bra default ; <slot> ; L:     (default far away)
    //   cmp/hs rB,r0 ; bt default ; L:                      (default near)
    //   cmp/hs rB,r0 ; bf L ; mov.l D,r0 ; jmp @r0 ; <slot> ; L:   (default out of bra's reach)
    uint32_t cmp_at = 0;
    const auto bf_over = [&](uint32_t a) { return insn(a).op == Op::bf && insn(a).branch_target(a) == at - 8; };
    if (insn(at - 10).op == Op::bt) {
        cmp_at = at - 12;
    } else if (insn(at - 12).op == Op::bra && bf_over(at - 14)) {
        cmp_at = at - 16;
    } else if (insn(at - 12).op == Op::jmp && insn(at - 14).op == Op::mov_l_pc && bf_over(at - 16)) {
        cmp_at = at - 18;
    } else {
        return false;
    }
    const Insn cmp = insn(cmp_at), limit = insn(cmp_at - 2);
    if (cmp.op != Op::cmp_hs || cmp.n() != 0 || cmp.m() == 0) return false;
    const unsigned bound_reg = cmp.m();
    int64_t count = 0;
    if (limit.op == Op::mov_imm && limit.n() == bound_reg) {
        count = limit.simm8();
    } else if (limit.op == Op::mov_w_pc && limit.n() == bound_reg) {
        const uint32_t lit = limit.pc_address(cmp_at - 2);
        if (!boot_.mapped(lit, 2)) return false;
        count = static_cast<int16_t>(boot_.u16(lit));
    } else {
        return false;
    }
    if (count <= 0 || count > 4096) return false;
    out.at = at;
    out.table = mova.pc_address(at - 4);
    out.targets.clear();
    for (int64_t i = 0; i < count; ++i) {
        const uint32_t entry = out.table + 2 * static_cast<uint32_t>(i);
        if (!boot_.mapped(entry, 2)) return false;
        const uint32_t target = at + 4 + static_cast<uint32_t>(static_cast<int16_t>(boot_.u16(entry)));
        if (!in_image(target)) return false;
        out.targets.push_back(target);
    }
    return true;
}

bool Cfg::resolve_indexed_table(uint32_t at, JumpTable& out) const {
    if (at < boot_.base() + 10) return false;
    const Insn branch = insn(at), extension = insn(at - 2);
    const bool unsigned_offset = extension.op == Op::extu_b || extension.op == Op::extu_w;
    const uint32_t load_at = at - (unsigned_offset ? 4u : 2u);
    const Insn load = insn(load_at);
    if (branch.op != Op::braf || load.n() != branch.n() || load.m() == 0 ||
        (load.op != Op::mov_b_load_r0 && load.op != Op::mov_w_load_r0)) return false;
    const unsigned index = load.m();
    const uint32_t width = load.op == Op::mov_b_load_r0 ? 1u : 2u;
    if (unsigned_offset && (extension.n() != branch.n() || extension.m() != branch.n() ||
                           (extension.op == Op::extu_b) != (width == 1))) return false;
    uint32_t mova_at = load_at - 2;
    if (width == 2) {
        const Insn scale = insn(mova_at);
        if (scale.n() != index || (scale.op != Op::shll && !(scale.op == Op::add && scale.m() == index))) return false;
        mova_at -= 2;
    }
    const Insn mova = insn(mova_at);
    if (mova.op != Op::mova) return false;

    const Insn copy = insn(mova_at - 2);
    const bool copied_index = copy.op == Op::mov && copy.n() == index;
    const uint32_t body = mova_at - (copied_index ? 2u : 0u);
    const unsigned selector = copied_index ? copy.m() : index;
    uint32_t cmp_at = body - 4;
    if (insn(body - 2).op != Op::bt) {
        const uint32_t accept_at = body - 6;
        const Insn accept = insn(accept_at);
        if (accept.op != Op::bf || accept.branch_target(accept_at) != body || insn(body - 4).op != Op::bra)
            return false;
        cmp_at = accept_at - 2;
    }
    // Scheduled moves can sit between the compare and the branch.
    for (unsigned i = 0; i < 2; ++i) {
        const Insn scheduled = insn(cmp_at);
        if ((scheduled.op != Op::mov_l_pc && scheduled.op != Op::mov) || scheduled.n() == selector) break;
        cmp_at -= 2;
    }
    const Insn cmp = insn(cmp_at);
    const unsigned limit_reg = cmp.m();
    if ((cmp.op != Op::cmp_hi && cmp.op != Op::cmp_hs) || cmp.n() != selector || limit_reg == selector) return false;

    // The compiler may load the bound before copying and normalising the selector.
    for (uint32_t distance = 2; distance <= 8; distance += 2) {
        const uint32_t pc = cmp_at - distance;
        const Insn in = insn(pc);
        if (in.op == Op::mov_imm && in.n() == limit_reg) {
            const int count = in.simm8() + (cmp.op == Op::cmp_hi ? 1 : 0);
            const uint32_t table = mova.pc_address(mova_at);
            if (count < 2 || table < at + 4 || !boot_.mapped(table, width * static_cast<uint32_t>(count))) return false;
            out = {at, table, {}, width};
            for (uint32_t i = 0; i < static_cast<uint32_t>(count); ++i) {
                const uint32_t a = table + width * i;
                const uint32_t raw = width == 1 ? boot_.u8(a) : boot_.u16(a);
                const int displacement = unsigned_offset ? static_cast<int>(raw) :
                    width == 1 ? static_cast<int8_t>(raw) : static_cast<int16_t>(raw);
                const uint32_t target = at + 4 + static_cast<uint32_t>(displacement);
                if (!in_image(target) || (target >= table && target < table + width * static_cast<uint32_t>(count))) return false;
                out.targets.push_back(target);
            }
            return true;
        }
        if (!in.valid() || (sh4::spec(in.op).flags & sh4::kBranch) || (sh4::gpr_writes(in) & (1u << limit_reg))) return false;
    }
    return false;
}

// The same switches where the bound isn't in the instructions just before the compare: it was set
// in an earlier block, is the value the selector was just found equal to (`cmp/eq #4,r0 ; bt` and
// then `cmp/hi r0,r5`), or sits behind moves scheduled in between, or the branch is a delayed one.
// The table says its own length then: GCC puts it straight after the braf and the first of its
// labels straight after it, so it ends at the lowest target its entries name, or before that at an
// entry that names none (its padding). 18 Wheeler's 0x8C0DAB00 has three such switches, which pick
// a driver's words at the end of a match; each was lifted as a jump to an address with no function.
bool Cfg::resolve_unbounded_table(uint32_t at, JumpTable& out) const {
    if (at < boot_.base() + 8) return false;
    const Insn branch = insn(at), extension = insn(at - 2);
    const bool unsigned_offset = extension.op == Op::extu_b || extension.op == Op::extu_w;
    uint32_t pc = at - (unsigned_offset ? 4u : 2u);
    const Insn load = insn(pc);
    if (branch.op != Op::braf || load.n() != branch.n() || load.m() == 0 ||
        (load.op != Op::mov_b_load_r0 && load.op != Op::mov_w_load_r0)) return false;
    const unsigned index = load.m();
    const uint32_t width = load.op == Op::mov_b_load_r0 ? 1u : 2u;
    if (unsigned_offset && (extension.n() != branch.n() || extension.m() != branch.n() ||
                           (extension.op == Op::extu_b) != (width == 1))) return false;
    pc -= 2;
    const auto scales = [&](const Insn& in) {
        return in.n() == index && (in.op == Op::shll || (in.op == Op::add && in.m() == index));
    };
    bool scaled = width == 1;
    if (!scaled && scales(insn(pc))) scaled = true, pc -= 2;
    const uint32_t mova_at = pc;
    if (insn(mova_at).op != Op::mova) return false;
    const uint32_t table = insn(mova_at).pc_address(mova_at);
    if (table < at + 4 || table > at + 6) return false;
    // A compare of the index (or of what it was copied from) and the branch it decides.
    unsigned selector = index;
    bool guarded = false, compared = false;
    uint32_t first = boot_.end();  // the lowest label: the table ends before it
    for (uint32_t back = 2; back <= 24 && !compared && mova_at - back >= boot_.base(); back += 2) {
        const Insn in = insn(mova_at - back);
        if (!in.valid()) return false;
        const bool conditional = in.op == Op::bt || in.op == Op::bf || in.op == Op::bt_s || in.op == Op::bf_s;
        // Where these branches go is code too: the default's, which no entry need name.
        if (conditional || in.op == Op::bra)
            if (const uint32_t label = in.branch_target(mova_at - back); label > table) first = std::min(first, label);
        if (conditional) guarded = true;
        else if (in.op == Op::mov && in.n() == selector) selector = in.m();
        else if (!scaled && scales(in)) scaled = true;
        else if (in.op == Op::cmp_hi || in.op == Op::cmp_hs) compared = in.n() == selector, out.compare = mova_at - back;
        else if (sh4::gpr_writes(in) & (1u << selector)) return false;
    }
    if (!guarded || !compared || !scaled) return false;
    out = {at, table, {}, width, out.compare};
    uint32_t a = table;
    for (; a + width <= first && boot_.mapped(a, width); a += width) {
        const uint32_t raw = width == 1 ? boot_.u8(a) : boot_.u16(a);
        const int displacement = unsigned_offset ? static_cast<int>(raw) :
            width == 1 ? static_cast<int8_t>(raw) : static_cast<int16_t>(raw);
        const uint32_t target = at + 4 + static_cast<uint32_t>(displacement);
        if (!in_image(target) || target < a + width) break;
        first = std::min(first, target);
        out.targets.push_back(target);
    }
    // All of it was read if only padding (zeros or a nop) is left before the first label.
    out.whole = first - a < 4;
    for (; out.whole && a < first; ++a)
        if (const uint8_t left = boot_.u8(a); left != 0 && !(left == 9 && (a & 1) == 0)) out.whole = false;
    return out.targets.size() >= 2;
}

// A table of branches run through: braf into `bra label ; slot` pairs, one for each index, an empty
// one two nops. Its length is the mask the index was just cut to (`and #7,r0 ; shll2 r0`, or
// `and #28,r0`, scaled already), or the known build's.
bool Cfg::resolve_branch_table(uint32_t at, JumpTable& out) const {
    if (at < boot_.base() + 4) return false;
    const Insn mask = insn(at - 4), scale = insn(at - 2);
    const uint32_t table = at + 4;
    uint32_t count = 0;
    bool masked = true;
    if (insn(at).n() == 0 && mask.op == Op::and_imm && scale.op == Op::shll2 && scale.n() == 0) {
        count = mask.imm8() + 1;
    } else if (insn(at).n() == 0 && scale.op == Op::and_imm && (scale.imm8() & 3) == 0) {
        count = scale.imm8() / 4 + 1;
    } else if (build_) {
        const auto known = std::ranges::find(build_->branch_tables, table, &CodeTableRange::address);
        if (known != build_->branch_tables.end()) count = known->count, masked = false;
    }
    if (count < 2 || (masked && (count & (count - 1)) != 0) || !boot_.mapped(table, count * 4)) return false;
    out = {at, table, {}, 0};
    bool branches = false;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t entry = table + 4 * i;
        const Insn first = insn(entry), slot = insn(entry + 2);
        if (first.op == Op::bra && in_image(first.branch_target(entry)) && slot.valid() &&
            !(sh4::spec(slot.op).flags & sh4::kBranch)) branches = true;
        else if (first.op != Op::nop || slot.op != Op::nop) return false;
        out.targets.push_back(entry);
    }
    return branches;
}

bool Cfg::resolve_address_table(uint32_t at, JumpTable& out) const {
    if (at < boot_.base() + 8 || insn(at).op != Op::jmp) return false;
    const unsigned reg = insn(at).n();
    for (uint32_t back = 2; back <= 4; back += 2) {
        const Insn load = insn(at - back), lit = insn(at - back - 2);
        if (load.op != Op::mov_l_load_r0 || load.n() != reg || load.m() != reg) continue;
        if (lit.op != Op::mov_l_pc || lit.n() != reg) return false;
        // The instruction between, if any, is the index's adjustment (add #imm,r0).
        if (back == 4 && (insn(at - 2).op != Op::add_imm || insn(at - 2).n() != 0)) return false;
        const uint32_t pool = lit.pc_address(at - back - 2);
        if (!boot_.mapped(pool, 4)) return false;
        const uint32_t table = guest_code_address(boot_.u32(pool));
        if (table <= at + 4 || !boot_.mapped(table, 4)) return false;
        out.at = at, out.table = table, out.entry = 4;
        out.targets.clear();
        for (uint32_t e = table; boot_.mapped(e, 4) && out.targets.size() < 256; e += 4) {
            const uint32_t target = guest_code_address(boot_.u32(e));
            if ((target & 1u) || target < at + 4 || target >= table) break;
            out.targets.push_back(target);
        }
        return out.targets.size() >= 2;
    }
    return false;
}

Function Cfg::explore(uint32_t start, uint32_t bound) const {
    Function f;
    f.start = start;
    f.bound = bound;
    f.arbitrary_fp_entry = build_ &&
        (start == build_->interrupt_entry || std::ranges::contains(build_->dynamic_fp_entries, start));

    struct Edge {
        uint32_t pc;
        State state;
    };

    // One instruction (with its delay slot, if it has one): where control
    // goes next and with which constants. With `record`, also what it tells
    // us about the function.
    // The state after one instruction that isn't a branch (delay slots
    // included). With `record`, also what the instruction tells us.
    const auto transfer = [&](const Insn& in, uint32_t pc, const State& st, bool record) {
        State s = st;
        if (const uint8_t need = fp_needs(in); need && record) {
            f.fp_modes.emplace_back(pc, static_cast<uint8_t>((st.fp & st.fp_known) | st.fp_known << 4));
            const int pr = fp_required_pr(in.op);
            if (need & ~st.fp_known) f.fp_unknown.push_back(pc);
            else if (pr >= 0 && ((st.fp & kFpPr) != 0) != (pr == 1)) f.fp_wrong.push_back(pc);
        }
        const unsigned n = in.n(), m = in.m();
        // A constant used as an address to read or write through (seed_literals: not a function's).
        if (record && (sh4::spec(in.op).flags & (sh4::kLoad | sh4::kStore)) && !(sh4::spec(in.op).flags & sh4::kPcRelative))
            for (const sh4::Opnd o : sh4::spec(in.op).operands) {
                using enum sh4::Opnd;
                const auto note = [&](unsigned r) {
                    if (st.has(r)) f.derefs.insert(guest_code_address(st.value[r]));
                };
                if (o == AtRn || o == AtRnDec || o == AtRnInc || o == AtD4RnL || o == AtR0Rn) note(n);
                if (o == AtRm || o == AtRmInc || o == AtD4RmB || o == AtD4RmW || o == AtD4RmL || o == AtR0Rm) note(m);
                if (o == AtR0Rn || o == AtR0Rm) note(0);
            }
        s.forget(sh4::gpr_writes(in));
        // Bitwise operations keep what is known bit by bit: this is what
        // follows FPSCR through "sts fpscr,rN ; or/and mask,rN ; lds rN,fpscr".
        const auto bitwise = [&](unsigned dest, uint32_t va, uint32_t ka, uint32_t vb, uint32_t kb) {
            const uint32_t a1 = va & ka, a0 = ~va & ka, b1 = vb & kb, b0 = ~vb & kb;
            uint32_t one = 0, zero = 0;
            if (in.op == Op::and_ || in.op == Op::and_imm) one = a1 & b1, zero = a0 | b0;
            else if (in.op == Op::or_ || in.op == Op::or_imm) one = a1 | b1, zero = a0 & b0;
            else one = (a1 & b0) | (a0 & b1), zero = (a1 & b1) | (a0 & b0);  // xor
            s.set_bits(dest, one, one | zero);
        };
        switch (in.op) {
        case Op::mov_l_pc: {
            const uint32_t lit = in.pc_address(pc);
            if (record) f.literals[lit] = 4;  // a longword: the larger of the two reads of one address
            if (boot_.mapped(lit, 4)) s.set(n, boot_.u32(lit));
            else if (record) f.bad.push_back(pc);
            break;
        }
        case Op::mov_w_pc: {
            const uint32_t lit = in.pc_address(pc);
            if (record) f.literals.try_emplace(lit, 2);  // keeps 4 where a mov.l reads the address too
            if (boot_.mapped(lit, 2)) s.set(n, static_cast<uint32_t>(static_cast<int16_t>(boot_.u16(lit))));
            else if (record) f.bad.push_back(pc);
            break;
        }
        case Op::mova:
            if (record) f.movas.insert(in.pc_address(pc));
            s.set(0, in.pc_address(pc));
            break;
        case Op::mov_imm: s.set(n, static_cast<uint32_t>(in.simm8())); break;
        case Op::mov: s.set_bits(n, st.value[m], st.bits[m]); break;
        case Op::add_imm:
            if (st.has(n)) s.set(n, st.value[n] + static_cast<uint32_t>(in.simm8()));
            break;
        case Op::and_: case Op::or_: case Op::xor_:
            bitwise(n, st.value[n], st.bits[n], st.value[m], st.bits[m]);
            break;
        case Op::and_imm: case Op::or_imm: case Op::xor_imm:
            bitwise(0, st.value[0], st.bits[0], in.imm8(), ~0u);
            break;
        case Op::sts_fpscr:
            s.set_bits(n, static_cast<uint32_t>(st.fp) << kFpscrShift, static_cast<uint32_t>(st.fp_known) << kFpscrShift);
            break;
        case Op::lds_fpscr:
            s.fp_known = static_cast<uint8_t>(st.bits[n] >> kFpscrShift & 7);
            s.fp = static_cast<uint8_t>(st.value[n] >> kFpscrShift & s.fp_known);
            if (record) f.changes_fp_mode = true;
            break;
        case Op::sts_l_fpscr:
            if (n == 15) s.saved = st.fp, s.saved_known = st.fp_known, s.saved_valid = true;
            break;
        case Op::lds_l_fpscr:
            // The value popped is taken to be the one this function pushed
            // (the compiler's save and restore around a change of mode).
            if (n == 15 && st.saved_valid) s.fp = st.saved, s.fp_known = st.saved_known;
            else s.fp = 0, s.fp_known = 0;
            if (record) f.changes_fp_mode = true;
            break;
        // A new SR may select the other bank of r0-r7 (SR.RB): nothing known of them survives it.
        case Op::ldc_sr: case Op::ldc_l_sr:
            s.forget(0x00FF);
            break;
        case Op::fschg:
            s.fp ^= kFpSz;
            if (record) f.changes_fp_mode = true;
            break;
        case Op::frchg:
            s.fp ^= kFpFr;
            if (record) f.changes_fp_mode = true;
            break;
        default: break;
        }
        return s;
    };
    // Leaving the function, or calling out of it: the mode must be the one
    // every function is entered with, or the proof for the others breaks.
    const auto leaves = [&](uint32_t pc, const State& s, bool record) {
        if (record && (s.fp_known != kFpAll || s.fp != entry_mode_)) f.fp_leaks.push_back(pc);
    };
    // The mode a callee returns in (the entry mode unless found otherwise).
    const auto exit_of = [&](uint32_t target) -> std::pair<uint8_t, uint8_t> {
        if (const auto it = fp_exits_.find(target); it != fp_exits_.end()) return it->second;
        return {entry_mode_, kFpAll};
    };
    // Returning, in mode (fp, known): the function's exit mode is the meet of them all.
    const auto exits = [&](uint8_t fp, uint8_t known, bool record) {
        if (!record) return;
        if (!f.fp_exit_seen) {
            f.fp_exit = fp & known, f.fp_exit_known = known, f.fp_exit_seen = true;
            return;
        }
        f.fp_exit_known = static_cast<uint8_t>(f.fp_exit_known & known & ~(f.fp_exit ^ fp));
        f.fp_exit = static_cast<uint8_t>(f.fp_exit & f.fp_exit_known);
    };

    // Where the function's code may run to: its bound, or further where a jump through an address
    // table goes on to code past another entry point (resolve_address_table).
    uint32_t reach = bound;
    const auto step = [&](uint32_t pc, const State& st, std::vector<Edge>& out, bool record) {
        const Insn in = insn(pc);
        if (!in.valid()) {
            if (record) f.bad.push_back(pc);
            return;
        }
        const uint32_t flags = sh4::spec(in.op).flags;
        // Straight on to `next`, unless that leaves the function.
        const auto fall = [&](uint32_t next, const State& s) {
            if (next < reach) out.push_back({next, s});
            else if (bound < boot_.end()) {
                if (record) f.falls_into = bound;
                leaves(pc, s, record);  // running into the next function is a tail call to it
                const auto [fp, known] = exit_of(bound);
                exits(fp, known, record);
            } else if (record) f.bad.push_back(pc);  // ran off the end of the image
        };
        // A branch to `t`: inside the function, or a tail call.
        const auto edge = [&](uint32_t t, const State& s) {
            if (!in_image(t)) {
                if (record) f.bad.push_back(pc);
            } else if (t >= start && t < reach) {
                out.push_back({t, s});
                if (record) f.leaders.insert(t);
            } else {
                if (record) f.tails[pc] = t;
                leaves(pc, s, record);
                const auto [fp, known] = exit_of(t);
                exits(fp, known, record);
            }
        };

        if (!(flags & sh4::kBranch)) {
            fall(pc + 2, transfer(in, pc, st, record));
            return;
        }

        // A branch. The slot's instruction runs before the branch takes
        // effect, but after the branch has read its own operands.
        State after = st;
        uint32_t next = pc + 2;
        if (flags & sh4::kDelayed) {
            const uint32_t slot = pc + 2;
            const Insn s = insn(slot);
            if (slot >= reach || !s.valid() || (sh4::spec(s.op).flags & sh4::kSlotIllegal)) {
                if (record) f.bad_slots.push_back(pc);
                return;
            }
            if (record) f.slots.insert(slot);
            after = transfer(s, slot, st, record);
            next = pc + 4;
        }
        // After a call the callee may have changed any register. The mode is
        // the entry mode again: every function is checked to leave it so.
        State nothing{};
        nothing.fp = entry_mode_, nothing.fp_known = kFpAll;
        const auto after_call = [&](uint32_t target) {
            State s = nothing;
            const auto [fp, known] = exit_of(target);
            s.fp = fp, s.fp_known = known;
            return s;
        };
        nothing.saved = after.saved, nothing.saved_known = after.saved_known, nothing.saved_valid = after.saved_valid;
        const auto constant = [&](unsigned r) { return st.has(r); };
        switch (in.op) {
        case Op::bt: case Op::bf: case Op::bt_s: case Op::bf_s:
            edge(in.branch_target(pc), after);
            if (record && next < bound) f.leaders.insert(next);
            fall(next, after);
            break;
        case Op::bra: {
            // Once PR has been restored the function is leaving: a forward
            // bra then is a tail call to a function placed after this one,
            // even when nothing else has shown that function to exist yet.
            const auto restores_pr = [&](uint32_t a) { return insn(a).op == Op::lds_l_pr && insn(a).n() == 15; };
            const uint32_t target = in.branch_target(pc);
            if (target > pc && in_image(target) && (restores_pr(pc + 2) || restores_pr(pc - 2))) {
                if (record) f.tails[pc] = target;
                leaves(pc, after, record);
                const auto [fp, known] = exit_of(target);
                exits(fp, known, record);
            } else {
                edge(target, after);
            }
            break;
        }
        case Op::bsr:
            if (!in_image(in.branch_target(pc))) {
                if (record) f.bad.push_back(pc);
                break;
            }
            if (record) f.calls[pc] = in.branch_target(pc);
            leaves(pc, after, record);
            fall(next, after_call(in.branch_target(pc)));
            break;
        case Op::jsr: case Op::bsrf: {
            const uint32_t target = in.op == Op::jsr ? guest_code_address(st.value[in.n()]) : pc + 4 + st.value[in.n()];
            if (record) {
                if (constant(in.n()) && in_image(target)) f.calls[pc] = target;
                else f.icalls.push_back(pc);
            }
            leaves(pc, after, record);
            fall(next, constant(in.n()) && in_image(target) ? after_call(target) : nothing);
            break;
        }
        case Op::jmp: case Op::braf: {
            uint32_t target = in.op == Op::jmp ? st.value[in.n()] : pc + 4 + st.value[in.n()];
            // An uncached (P2) alias of the program's own code: start-up switches to it to set up
            // the cache. It is the same code.
            const bool uncached = (target >> 29) == 5;
            target = guest_code_address(target);
            JumpTable table;
            if (constant(in.n()) && in_image(target)) {
                // A compiler branches inside a function with bra, bt and bf;
                // a jump through a constant is a tail call, unless it goes
                // back into code this function has already been through, or to
                // this function's own code uncached.
                if (target >= start && (target < pc || (uncached && target < bound))) {
                    edge(target, after);
                    if (record) f.jumps[pc] = target;
                }
                else {
                    if (record) f.tails[pc] = target;
                    leaves(pc, after, record);
                    const auto [fp, known] = exit_of(target);
                    if (build_) {
                        for (const auto& call : build_->jump_returns) {
                            if (call.jump != pc) continue;
                            if (record) f.jump_returns[pc] = call.resume;
                            edge(call.resume, after_call(target));
                            return;
                        }
                    }
                    exits(fp, known, record);
                }
            } else if (in.op == Op::braf && !constant(in.n()) &&
                       (resolve_table(pc, table) || resolve_indexed_table(pc, table) || resolve_unbounded_table(pc, table) ||
                        resolve_branch_table(pc, table))) {
                State s = after;
                s.forget(static_cast<uint16_t>(1u | 1u << insn(pc - 2).m()));
                for (const uint32_t t : table.targets) edge(t, s);
                if (record) f.jtabs.push_back(std::move(table));
            } else if (in.op == Op::jmp && !constant(in.n()) && resolve_address_table(pc, table)) {
                // The code between the jmp and its table is this function's, even where another
                // entry point (the routine's sibling) starts before it.
                State s = after;
                s.forget(static_cast<uint16_t>(1u << in.n()));
                reach = std::max(reach, table.table);
                for (const uint32_t t : table.targets) edge(t, s);
                if (record) f.jtabs.push_back(std::move(table));
            } else {
                if (record) f.itails.push_back(pc);
                leaves(pc, after, record);
                exits(entry_mode_, kFpAll, record);
            }
            break;
        }
        case Op::rts:
            if (record) f.returns = true;
            exits(after.fp, after.fp_known, record);
            break;
        case Op::rte:  // an interrupt returns to whatever mode it interrupted
            if (record) f.returns = true;
            break;
        default:
            if (record) f.bad.push_back(pc);  // a branch this pass doesn't know: a decoder table change
            break;
        }
    };

    // Constants to a fixed point. States only ever lose registers, so this ends.
    std::unordered_map<uint32_t, State> in;
    State entry{};
    entry.fp = entry_mode_, entry.fp_known = f.arbitrary_fp_entry ? 0 : kFpAll;
    std::vector<Edge> work{{start, entry}}, out;
    while (!work.empty()) {
        const Edge e = work.back();
        work.pop_back();
        const auto it = in.find(e.pc);
        if (it == in.end()) {
            in.emplace(e.pc, e.state);
        } else {
            const State m = meet(it->second, e.state);
            if (m == it->second) continue;
            it->second = m;
        }
        out.clear();
        step(e.pc, in.at(e.pc), out, false);
        work.insert(work.end(), out.begin(), out.end());
    }

    // What is reachable with the final constants, and what it says.
    std::unordered_set<uint32_t> seen;
    std::vector<uint32_t> stack{start};
    f.leaders.insert(start);
    while (!stack.empty()) {
        const uint32_t pc = stack.back();
        stack.pop_back();
        if (!seen.insert(pc).second) continue;
        out.clear();
        step(pc, in.at(pc), out, true);
        for (const Edge& e : out) stack.push_back(e.pc);
    }
    for (const uint32_t pc : seen)
        if (insn(pc).valid()) f.insns.push_back(pc);
    for (const uint32_t slot : f.slots) {
        if (seen.contains(slot)) f.slot_targets.push_back(slot);
        else f.insns.push_back(slot);
    }
    std::ranges::sort(f.insns);
    for (const JumpTable& t : f.jtabs) f.movas.erase(t.table);
    std::ranges::sort(f.fp_modes);
    // An instruction reached in two modes that differ in a bit its meaning depends on (a delay slot
    // also branched to, after a mode change) has no one meaning: unproven, so the function is
    // lifted with the mode read at run time rather than in one of the two.
    for (size_t i = 1; i < f.fp_modes.size(); ++i) {
        const auto& [pc, mode] = f.fp_modes[i];
        if (pc == f.fp_modes[i - 1].first && ((mode ^ f.fp_modes[i - 1].second) & fp_needs(insn(pc))))
            f.fp_unknown.push_back(pc);
    }
    f.fp_modes.erase(std::unique(f.fp_modes.begin(), f.fp_modes.end()), f.fp_modes.end());
    for (auto* v : {&f.bad, &f.bad_slots, &f.slot_targets, &f.icalls, &f.itails, &f.fp_unknown, &f.fp_wrong, &f.fp_leaks}) {
        std::ranges::sort(*v);
        v->erase(std::unique(v->begin(), v->end()), v->end());
    }
    std::ranges::sort(f.jtabs, {}, &JumpTable::at);
    // A label placed before its table would have cut the table short (resolve_unbounded_table): where
    // the bound is known at the compare, it says how many there are. Where it isn't, what follows the
    // table's last label does.
    for (const JumpTable& t : f.jtabs) {
        if (!t.compare) continue;
        const auto state = in.find(t.compare);
        const Insn compare = insn(t.compare);
        if (state == in.end() || !state->second.has(compare.m())) {
            if (!t.whole) f.odd_tables[t.at] = 0;
            continue;
        }
        const uint32_t allowed = state->second.value[compare.m()] + (compare.op == Op::cmp_hi ? 1u : 0u);
        if (allowed != t.targets.size()) f.odd_tables[t.at] = allowed;
    }
    f.end = f.insns.empty() ? start : f.insns.back() + 2;
    return f;
}

bool Cfg::explore_all() {
    bool any = false;
    for (bool changed = true; changed;) {
        changed = false;
        const std::vector<std::pair<uint32_t, Origin>> snapshot(starts_.begin(), starts_.end());
        for (const auto& [start, origin] : snapshot) {
            const uint32_t bound = bound_of(start);
            const auto known = funcs_.find(start);
            if (known != funcs_.end() && known->second.bound == bound) {
                known->second.origin = starts_.at(start);
                continue;
            }
            Function f = explore(start, bound);
            f.origin = starts_.at(start);
            for (const auto& [site, target] : f.calls) changed |= add_start(target, Origin::Call);
            for (const auto& [site, target] : f.tails) changed |= add_start(target, Origin::TailCall);
            funcs_[start] = std::move(f);
        }
        any |= changed;
    }
    return any;
}

void Cfg::claim(const Function& f, std::vector<Kind>& kinds) const {
    const uint32_t base = boot_.base();
    const auto mark = [&](uint32_t a, uint32_t n, Kind k, bool overwrite) {
        for (uint32_t i = 0; i < n; ++i)
            if (boot_.mapped(a + i) && (overwrite || kinds[a + i - base] == Kind::Unknown)) kinds[a + i - base] = k;
    };
    for (const uint32_t pc : f.insns) mark(pc, 2, Kind::Code, true);
    for (const auto& [a, size] : f.literals) mark(a, size, Kind::Literal, false);
    for (const uint32_t a : f.movas) mark(a, 4, Kind::Literal, false);
    for (const JumpTable& t : f.jtabs) mark(t.table, t.end() - t.table, Kind::Table, false);
}

std::vector<Cfg::Kind> Cfg::claims() const {
    std::vector<Kind> kinds(boot_.image().size(), Kind::Unknown);
    std::fill(kinds.begin() + (boot_.relocated_end() - boot_.base()),
              kinds.begin() + (boot_.entry() - boot_.base()), Kind::Unmapped);
    for (const auto& [start, f] : funcs_) claim(f, kinds);
    return kinds;
}

// Is a function explored on trial good enough to keep on weak evidence?
bool Cfg::acceptable(const Function& f, const std::vector<Kind>& kinds, bool pointed) const {
    if (!f.clean() || f.insns.empty()) return false;
    // Running into the next function is kept only as the compiler's tail call: its epilogue done,
    // or, where a pointer names this one, the caller's frame as it was.
    if (f.falls_into && !(starts_.contains(f.falls_into) && (epilogue_before(f.falls_into) || (pointed && enters_next_as_called(f)))))
        return false;
    const uint32_t base = boot_.base();
    const auto free_or = [&](uint32_t a, uint32_t n, Kind also) {
        for (uint32_t i = 0; i < n; ++i) {
            if (!boot_.mapped(a + i)) return false;
            const Kind k = kinds[a + i - base];
            if (k != Kind::Unknown && k != also) return false;
        }
        return true;
    };
    for (const uint32_t pc : f.insns)
        if (!free_or(pc, 2, Kind::Unknown)) return false;
    for (const auto& [a, size] : f.literals)
        if (!free_or(a, size, Kind::Literal)) return false;
    for (const JumpTable& t : f.jtabs)
        if (!free_or(t.table, t.end() - t.table, Kind::Unknown)) return false;
    // Its own literals mustn't be its own code either.
    for (const auto& [a, size] : f.literals)
        for (uint32_t i = 0; i < size; i += 2)
            if (std::ranges::binary_search(f.insns, (a + i) & ~1u)) return false;
    // What it calls or jumps to must at least be free to be code.
    const auto could_be_code = [&](uint32_t t) {
        const Kind k = kinds[t - base];
        return k == Kind::Code ? starts_.contains(t) : k == Kind::Unknown;
    };
    for (const auto& [site, target] : f.calls)
        if (!could_be_code(target) && !std::ranges::binary_search(f.insns, target) && !hidden_entry(target)) return false;
    for (const auto& [site, target] : f.tails)
        if (!could_be_code(target) && !splittable(target)) return false;
    return true;
}

bool Cfg::epilogue_before(uint32_t t) const {
    // Back over the next function's arguments, if any (at most four `mov #imm,rN` or `mov rM,rN`
    // into r4-r7: 0x8C0715E0 ends `lds.l @r15+,pr; mov #0,r4` and runs into 0x8C07160A), then
    // over the pops of saved registers (mov.l @r15+,rN; fmov @r15+,frN) to lds.l @r15+,pr.
    uint32_t a = t - 2;
    for (int args = 0; args < 4 && a >= boot_.base(); ++args, a -= 2) {
        const Insn in = insn(a);
        if ((in.op != Op::mov_imm && in.op != Op::mov) || in.n() < 4 || in.n() > 7) break;
    }
    for (uint32_t pops = 0; a >= boot_.base() && pops <= 16; a -= 2, ++pops) {
        const Insn in = insn(a);
        if (in.op == Op::lds_l_pr && in.n() == 15) return true;
        const bool pop = (in.op == Op::mov_l_load_inc || in.op == Op::fmov_load_inc) && in.m() == 15 && in.n() != 15;
        if (!pop) return false;
    }
    return false;
}

bool Cfg::enters_next_as_called(const Function& f) const {
    // One straight run up to the next function (calls return into it).
    if (!f.falls_into || f.falls_into <= f.start || !f.tails.empty() || !f.itails.empty() || !f.jtabs.empty() ||
        f.insns.size() * 2 != f.falls_into - f.start)
        return false;
    int stack = 0, fp_saves = 0;     // bytes pushed; floating-point registers pushed
    bool pr_saved = false, pr_lost = false;
    uint16_t changed = 0;            // of r8-r14, the caller's: written and not popped since
    for (const uint32_t pc : f.insns) {
        const Insn in = insn(pc);
        const uint32_t flags = sh4::spec(in.op).flags;
        if (flags & sh4::kBranch) {
            if (!(flags & sh4::kCall) || !pr_saved) return false;  // a call would lose the caller's PR
            pr_lost = true;
            continue;
        }
        const bool on_stack = in.n() == 15;
        if (in.op == Op::sts_l_pr && on_stack) {
            if (pr_saved || pr_lost) return false;
            pr_saved = true, stack += 4;
        } else if (in.op == Op::lds_l_pr && on_stack) {
            if (!pr_saved) return false;
            pr_saved = pr_lost = false, stack -= 4;
        } else if (in.op == Op::lds_pr || in.op == Op::lds_l_pr) {
            return false;
        } else if (in.op == Op::mov_l_store_dec && on_stack) {
            stack += 4;
        } else if (in.op == Op::mov_l_load_inc && in.m() == 15 && !on_stack) {
            stack -= 4;
            changed &= static_cast<uint16_t>(~(1u << in.n()));
        } else if (in.op == Op::fmov_store_dec && on_stack) {
            ++fp_saves;
        } else if (in.op == Op::fmov_load_inc && in.m() == 15) {
            --fp_saves;
        } else if (in.op == Op::add_imm && on_stack) {
            stack -= static_cast<int8_t>(in.word & 0xFF);
        } else {
            const uint16_t writes = sh4::gpr_writes(in);
            if (writes & 0x8000u) return false;
            changed |= static_cast<uint16_t>(writes & 0x7F00u);
        }
        if (stack < 0 || fp_saves < 0) return false;
    }
    return stack == 0 && fp_saves == 0 && !pr_saved && !pr_lost && changed == 0;
}

bool Cfg::hidden_entry(uint32_t t) const {
    if ((t & 1u) || starts_.contains(t) || !in_image(t) || t < boot_.base() + 4) return false;
    const auto owner = funcs_.upper_bound(t);
    if (owner == funcs_.begin()) return false;
    const Function& o = std::prev(owner)->second;
    if (!std::ranges::binary_search(o.insns, t) || o.slots.contains(t)) return false;
    if (epilogue_before(t)) return true;
    const Insn ender = insn(t - 4);
    const bool ends = ender.op == Op::rts || ender.op == Op::bra || ender.op == Op::jmp || ender.op == Op::braf;
    if (ends && o.slots.contains(t - 2)) return true;
    return splittable(t);
}

bool Cfg::splittable(uint32_t t) const {
    if ((t & 1u) || starts_.contains(t) || !in_image(t)) return false;
    const auto owner = funcs_.upper_bound(t);
    if (owner == funcs_.begin()) return false;
    const Function& o = std::prev(owner)->second;
    // (A function entered in the interrupted code's or its caller's mode, the exception entry
    // above all, is kept whole: its parts would be analysed as entered in the program's mode.)
    if (!o.clean() || o.insns.empty() || o.arbitrary_fp_entry) return false;
    // (A function calling setjmp is lifted resumable at the call: kept whole.)
    if (setjmp_ && (o.start == setjmp_ || std::ranges::any_of(o.calls, [&](const auto& call) { return call.second == setjmp_; })))
        return false;
    if (build_) {
        const auto names = [&](std::span<const uint32_t> list) { return std::ranges::find(list, o.start) != list.end(); };
        if (names(build_->replaced) || names(build_->wrapped)) return false;
        for (const auto& range : build_->function_ranges)
            if (range.entry == o.start) return false;
    }
    // Where the function may be cut: one of its instructions past its start, not a delay slot,
    // and not where a jump the known-build table names resumes.
    const auto cuttable = [&](uint32_t x) {
        if (x <= o.start || o.slots.contains(x) || !std::ranges::binary_search(o.insns, x)) return false;
        if (build_)
            for (const auto& call : build_->jump_returns)
                if (call.resume == x || call.jump == x) return false;
        return true;
    };
    if (!cuttable(t)) return false;
    // Cutting at `t` may turn other edges inside the function into edges between its parts: each
    // must go forward (a backward one is a loop through a tail call, which would grow the host's
    // stack on every turn), and its target becomes a cut too, until no new one appears.
    std::set<uint32_t> cuts{t};
    for (int round = 0; round < 16; ++round) {
        std::vector<uint32_t> from{o.start};
        from.insert(from.end(), cuts.begin(), cuts.end());
        std::vector<Function> parts;
        bool grew = false;
        for (size_t i = 0; i < from.size(); ++i) {
            const bool last = i + 1 == from.size();
            const uint32_t lo = from[i], hi = last ? o.bound : from[i + 1];
            Function p = explore(lo, hi);
            if (!p.clean() || p.insns.empty() || p.insns.front() < lo || p.insns.back() >= (last ? o.end : hi)) return false;
            for (const auto& [site, target] : p.tails) {
                const auto had = o.tails.find(site);
                if (had != o.tails.end() && had->second == target) continue;
                if (target <= site || !cuttable(target)) return false;
                grew |= cuts.insert(target).second;
            }
            for (const JumpTable& table : p.jtabs)
                if (std::ranges::any_of(table.targets, [&](uint32_t x) { return x < lo || x >= hi; })) return false;
            if (p.falls_into != (last ? o.falls_into : p.falls_into ? hi : 0)) return false;
            parts.push_back(std::move(p));
        }
        if (grew) continue;
        // Together, the parts must be exactly the function: the same instructions, literals,
        // calls, jumps and tables, and the same floating-point modes (a part entered in a mode the
        // function wasn't in there, or crossing to the next part in another mode, differs).
        size_t count = 0;
        for (const Function& p : parts) {
            count += p.insns.size();
            if (!std::ranges::includes(o.insns, p.insns)) return false;
        }
        if (count != o.insns.size()) return false;
        // (Keyed by the site, the parts' entries are apart; a literal several parts read is shared.)
        const auto same_map = [&](auto member, bool apart) {
            std::remove_cvref_t<decltype(o.*member)> both;
            size_t n = 0;
            for (const Function& p : parts) {
                both.insert((p.*member).begin(), (p.*member).end());
                n += (p.*member).size();
            }
            return (!apart || both.size() == n) && both == o.*member;
        };
        const auto same_list = [&](auto member) {
            std::remove_cvref_t<decltype(o.*member)> all, whole = o.*member;
            for (const Function& p : parts) all.insert(all.end(), (p.*member).begin(), (p.*member).end());
            std::ranges::sort(all);
            std::ranges::sort(whole);
            return all == whole;
        };
        if (!same_map(&Function::calls, true) || !same_map(&Function::jump_returns, true) || !same_map(&Function::jumps, true) ||
            !same_map(&Function::literals, false) || !same_map(&Function::movas, false))
            return false;
        if (!same_list(&Function::icalls) || !same_list(&Function::itails) || !same_list(&Function::fp_modes) ||
            !same_list(&Function::fp_unknown) || !same_list(&Function::fp_wrong) || !same_list(&Function::fp_leaks))
            return false;
        const auto key = [](const JumpTable& j) { return std::tuple(j.at, j.table, j.entry, j.targets); };
        std::vector<decltype(key(JumpTable{}))> tables, whole;
        for (const Function& p : parts)
            for (const JumpTable& j : p.jtabs) tables.push_back(key(j));
        for (const JumpTable& j : o.jtabs) whole.push_back(key(j));
        std::ranges::sort(tables);
        std::ranges::sort(whole);
        return tables == whole;
    }
    return false;
}

bool Cfg::acceptable_stub(uint32_t c, const std::vector<Kind>& kinds) const {
    const uint32_t base = boot_.base();
    if ((c & 1u) || !boot_.mapped(c, 2) || kinds[c - base] != Kind::Unknown) return false;
    // Unclaimed bytes, up to claimed code or the end of the run.
    uint32_t stop = c;
    while (boot_.mapped(stop, 2) && kinds[stop - base] == Kind::Unknown) stop += 2;
    // An instruction of a known function (not a delay slot), or a function's start.
    const auto known_code = [&](uint32_t t) {
        if (starts_.contains(t)) return true;
        const auto owner = funcs_.upper_bound(t);
        if (owner == funcs_.begin()) return false;
        const Function& o = std::prev(owner)->second;
        return std::ranges::binary_search(o.insns, t) && !o.slots.contains(t);
    };
    const Function trial = explore(c, stop);
    if (!trial.clean() || trial.insns.empty() || trial.insns.size() > 8) return false;  // a few instructions
    for (const uint32_t pc : trial.insns)
        if (kinds[pc - base] != Kind::Unknown) return false;
    if (trial.tails.empty() && !trial.falls_into) return false;
    for (const auto& [site, target] : trial.tails)
        if (!known_code(target)) return false;
    if (trial.falls_into && (trial.falls_into != stop || !known_code(stop))) return false;
    return trial.calls.empty() && trial.icalls.empty() && trial.itails.empty() && trial.jtabs.empty();
}

// Rejected literal pointers that are entry stubs (acceptable_stub), once everything else is found.
bool Cfg::seed_stubs() {
    const std::vector<Kind> kinds = claims();
    bool changed = false;
    for (auto it = rejected_.begin(); it != rejected_.end();) {
        const uint32_t c = *it;
        if (!starts_.contains(c) && acceptable_stub(c, kinds)) {
            // Its targets become functions when its owner is explored again, now bounded by it.
            add_start(c, Origin::Literal);
            const Function f = explore(c, bound_of(c));
            for (const auto& [site, target] : f.tails) add_start(target, Origin::TailCall);
            if (f.falls_into) add_start(f.falls_into, Origin::TailCall);
            it = rejected_.erase(it);
            changed = true;
        } else {
            ++it;
        }
    }
    return changed;
}

// A weak candidate vouches for what it calls and jumps to: accepting it makes
// those function starts with strong evidence. So each target that isn't a
// known function must be clean on trial too (one level down; theirs are
// checked when they are explored for real, and show up as suspects if not).
bool Cfg::targets_acceptable(const Function& f, const std::vector<Kind>& kinds) const {
    std::vector<Kind> with = kinds;
    claim(f, with);
    const auto ok = [&](uint32_t target) {
        if (starts_.contains(target) || (target >= f.start && target < f.end)) return true;
        return acceptable(explore(target, bound_of(target)), with);
    };
    for (const auto& [site, target] : f.calls)
        if (!hidden_entry(target) && !ok(target)) return false;
    for (const auto& [site, target] : f.tails)
        if (!ok(target) && !splittable(target)) return false;
    return true;
}

// Whether the straight run of instructions from `start` uses a register the caller left
// meaningless (r0, r1, r3, r8-r14) as an address or a jump target before setting it: compiled
// code never does; data read as instructions often does (`mov.w r0,@(r0,r0)` is 0x0005). r2
// (Hitachi's compiler passes a structure's return address there), r4-r7 (arguments) and r15 are
// the caller's.
bool Cfg::uses_unset_address(uint32_t start) const {
    constexpr uint16_t kUnset = 0x7F0B;  // r0, r1, r3, r8-r14
    const auto addresses = [](const Insn& in) {
        const sh4::Spec& sp = sh4::spec(in.op);
        uint16_t used = 0;
        for (const sh4::Opnd o : sp.operands) {
            using enum sh4::Opnd;
            if (o == AtRn || o == AtRnDec || o == AtRnInc || o == AtD4RnL || o == AtR0Rn) used |= 1u << in.n();
            if (o == AtRm || o == AtRmInc || o == AtD4RmB || o == AtD4RmW || o == AtD4RmL || o == AtR0Rm) used |= 1u << in.m();
            if (o == AtR0Rn || o == AtR0Rm || o == AtR0Gbr) used |= 1u;
        }
        if ((sp.flags & sh4::kIndirect) && sp.operands[0] == sh4::Opnd::Rn) used |= 1u << in.n();  // braf, bsrf
        return used;
    };
    uint16_t set = 0;
    for (uint32_t a = start, k = 0; k < 64; ++k, a += 2) {
        const Insn in = insn(a);
        if (!in.valid()) return false;
        if (addresses(in) & kUnset & ~set) return true;
        set |= sh4::gpr_writes(in);
        if (sh4::spec(in.op).flags & sh4::kBranch) {  // its slot, and no further
            const Insn slot = insn(a + 2);
            return slot.valid() && (addresses(slot) & kUnset & ~set) != 0;
        }
    }
    return false;
}

// Longwords that reached code loads from its pools and that point into the image, unless code
// uses that value as an address to read or write through (then it is a pointer to data), or the
// bytes there use a register no caller sets as an address before setting it. Data that happened
// to decode cleanly became functions: 18 Wheeler's European 1ST_READ.BIN had seven, buffers whose
// physical addresses (0x0C...) are handed to callees, 0x8C198498 from the literal at 0x8C02BE14
// among them. Callbacks are handed on as physical addresses too (0x8C0877A0 there), so those
// still count.
bool Cfg::seed_literals() {
    std::vector<Kind> kinds = claims();
    std::vector<uint32_t> candidates;
    for (const auto& [start, f] : funcs_)
        for (const auto& [a, size] : f.literals)
            if (size == 4 && boot_.mapped(a, 4)) candidates.push_back(guest_code_address(boot_.u32(a)));
    std::set<uint32_t> read_through;
    for (const auto& [start, f] : funcs_) read_through.insert(f.derefs.begin(), f.derefs.end());
    std::ranges::sort(candidates);
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
    bool changed = false;
    for (const uint32_t c : candidates) {
        if (!in_image(c) || starts_.contains(c) || kinds[c - boot_.base()] != Kind::Unknown || read_through.contains(c) ||
            uses_unset_address(c))
            continue;
        if (!tried_.insert(c).second) continue;
        const Function trial = explore(c, bound_of(c));
        if (!acceptable(trial, kinds, true) || !targets_acceptable(trial, kinds)) {
            rejected_.push_back(c);
            continue;
        }
        add_start(c, Origin::Literal);
        claim(trial, kinds);
        changed = true;
    }
    return changed;
}

bool Cfg::seed_inner_entries() {
    std::vector<uint32_t> candidates;
    for (const auto& [start, f] : funcs_)
        for (const auto& [a, size] : f.literals)
            if (size == 4 && boot_.mapped(a, 4)) candidates.push_back(guest_code_address(boot_.u32(a)));
    std::ranges::sort(candidates);
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
    std::set<uint32_t> split;  // owners split in this pass: explored again before another split
    bool changed = false;
    for (const uint32_t c : candidates) {
        if (!in_image(c) || starts_.contains(c)) continue;
        const auto owner = funcs_.upper_bound(c);
        if (owner == funcs_.begin()) continue;
        const Function& o = std::prev(owner)->second;
        if (c <= o.start || !std::ranges::binary_search(o.insns, c) || split.contains(o.start)) continue;
        if (!tried_.insert(c).second) continue;
        if (!splittable(c)) continue;
        split.insert(o.start);
        add_start(c, Origin::Literal);
        changed = true;
    }
    return changed;
}

// The first unclaimed word after each function and its pool.
bool Cfg::seed_gaps() {
    std::vector<Kind> kinds = claims();
    const uint32_t base = boot_.base();
    std::vector<uint32_t> ends;
    for (const auto& [start, f] : funcs_) ends.push_back(f.end);
    bool changed = false;
    for (uint32_t a : ends) {
        uint32_t padding = 0;
        for (; boot_.mapped(a, 2); a += 2) {
            const Kind k0 = kinds[a - base], k1 = kinds[a + 1 - base];
            if (k0 == Kind::Code || k1 == Kind::Code) break;
            if (k0 != Kind::Unknown || k1 != Kind::Unknown) continue;  // this function's pool or table
            if (!is_padding_word(boot_.u16(a)) || padding >= kMaxPadding) break;
            padding += 2;
        }
        if (!in_image(a) || kinds[a - base] != Kind::Unknown || starts_.contains(a)) continue;
        if (!tried_.insert(a).second) continue;
        const Function trial = explore(a, bound_of(a));
        if (!acceptable(trial, kinds) || !targets_acceptable(trial, kinds)) {
            rejected_.push_back(a);
            continue;
        }
        add_start(a, Origin::Gap);
        claim(trial, kinds);
        changed = true;
    }
    return changed;
}

// Longwords in unclaimed bytes that point at the first unclaimed word after
// claimed ones: tables of function pointers. The boundary matters: a pointer
// into the middle of unclaimed bytes could as well be a pointer to data. A
// word after two or more nops inside an unclaimed run is a boundary too: the
// compiler pads to a function's alignment with nops, and data that isn't
// claimed (a pool no reached code loads) can come before that padding. 18
// Wheeler's 0x8C0A44C0, called through a table at 0x8C1F5870 as 0x0C0A44C0,
// follows a few such words and then eleven nops, and wasn't found.
bool Cfg::seed_data_pointers() {
    std::vector<Kind> kinds = claims();
    const uint32_t base = boot_.base(), end = boot_.end();
    // The first word of each unclaimed run that isn't padding.
    std::set<uint32_t> boundaries;
    for (uint32_t a = base; a < end;) {
        if (kinds[a - base] != Kind::Unknown) {
            ++a;
            continue;
        }
        uint32_t e = a;
        while (e < end && kinds[e - base] == Kind::Unknown) ++e;
        uint32_t first = (a + 1) & ~1u, padding = 0;
        while (first + 2 <= e && is_padding_word(boot_.u16(first)) && padding < kMaxPadding) first += 2, padding += 2;
        if (first + 2 <= e && a > base) boundaries.insert(first);
        // Not after `bra`, `braf` or `jmp` and its slot: the compiler pads a
        // label inside a function the same way (18 Wheeler's 0x8C12E0F4 `bra`
        // and the loop at 0x8C12E100).
        // Zeros pad too, up to a function's 32-byte boundary (18 Wheeler's 0x8C076E60, after a
        // function nothing calls and its pool); zeros are data as often, so only there.
        uint32_t nops = 0, zeros = 0;
        uint16_t before = 0;
        for (uint32_t w = first; w + 2 <= e; w += 2) {
            const uint16_t word = boot_.u16(w);
            if (word == 0x0009) {
                ++nops, zeros = 0;
                continue;
            }
            if (word == 0x0000) {
                ++zeros, nops = 0;
                before = word;
                continue;
            }
            if (zeros >= 2 && (w & 31) == 0 && !uses_unset_address(w)) boundaries.insert(w);
            zeros = 0;
            const bool jump = (before & 0xF000) == 0xA000 || (before & 0xF0FF) == 0x0023 || (before & 0xF0FF) == 0x402B;
            if (nops >= 2 && (w & 3) == 0 && !jump) boundaries.insert(w);
            nops = 0;
            before = word;
        }
        a = e;
    }
    std::vector<uint32_t> candidates;
    for (uint32_t a = base; a + 4 <= end; a += 4) {
        bool unclaimed = true;
        for (uint32_t i = 0; i < 4; ++i) unclaimed &= kinds[a + i - base] == Kind::Unknown;
        if (!unclaimed) continue;
        const uint32_t v = guest_code_address(boot_.u32(a));
        if (boundaries.contains(v)) candidates.push_back(v);
    }
    std::ranges::sort(candidates);
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
    bool changed = false;
    for (const uint32_t c : candidates) {
        if (starts_.contains(c) || kinds[c - base] != Kind::Unknown) continue;
        if (!tried_.insert(c).second) continue;
        const Function trial = explore(c, bound_of(c));
        if (!acceptable(trial, kinds, true) || !targets_acceptable(trial, kinds)) {
            rejected_.push_back(c);
            continue;
        }
        add_start(c, Origin::DataPointer);
        claim(trial, kinds);
        changed = true;
    }
    return changed;
}

std::string Cfg::trial(uint32_t a) const {
    if (!in_image(a)) return "not an address of a word in the image\n";
    const std::vector<Kind> kinds = claims();
    const Function f = explore(a, bound_of(a));
    std::string s = std::format("{:08x}-{:08x} (bound {:08x}): {} instructions, {} literals, {} calls, {} tail calls, "
                                "{} indirect calls, {} indirect jumps, {} jump tables, returns: {}\n",
                                f.start, f.end, f.bound, f.insns.size(), f.literals.size(), f.calls.size(),
                                f.tails.size(), f.icalls.size(), f.itails.size(), f.jtabs.size(), f.returns);
    static constexpr const char* kKinds[] = {"unclaimed", "code", "a literal", "a jump table", "unmapped"};
    const auto kind = [&](uint32_t x) { return kKinds[static_cast<size_t>(kinds[x - boot_.base()])]; };
    if (starts_.contains(a)) s += "already a function\n";
    for (const uint32_t x : f.bad) s += std::format("reaches {:08x}: not an instruction, or outside the image\n", x);
    for (const uint32_t x : f.bad_slots) s += std::format("delayed branch at {:08x} has no legal delay slot\n", x);
    for (const uint32_t x : f.slot_targets) s += std::format("branches to the delay slot at {:08x}\n", x);
    if (f.falls_into) s += std::format("runs into the function at {:08x}\n", f.falls_into);
    for (const uint32_t pc : f.insns)
        if (kinds[pc - boot_.base()] != Kind::Unknown && !starts_.contains(a)) {
            s += std::format("its instruction at {:08x} is already {}\n", pc, kind(pc));
            break;
        }
    for (const auto& [x, size] : f.literals)
        if (boot_.mapped(x) && kinds[x - boot_.base()] == Kind::Code) s += std::format("its literal at {:08x} is code\n", x);
    for (const auto& [site, t] : f.calls)
        if (!starts_.contains(t)) s += std::format("calls {:08x} (from {:08x}), which is {} and not a function\n", t, site, kind(t));
    for (const auto& [site, t] : f.tails)
        if (!starts_.contains(t)) s += std::format("jumps to {:08x} (from {:08x}), which is {} and not a function\n", t, site, kind(t));
    if (!starts_.contains(a) && kinds[a - boot_.base()] == Kind::Code)
        s += splittable(a) ? "its function can be split here without a change\n" : "its function can't be split here\n";
    if (!starts_.contains(a))
        s += !targets_acceptable(f, kinds) || !acceptable(f, kinds, true) ? "would be rejected\n"
             : acceptable(f, kinds, false)                                ? "would be accepted\n"
                                                                          : "would be accepted where a pointer names it\n";
    return s;
}

std::vector<std::string> Cfg::blind_switches() const {
    std::vector<std::string> out;
    const auto to_functions = [&](uint32_t at) {
        return build_ && std::ranges::any_of(build_->branches_to_functions, [&](const BranchToFunctions& b) {
            return b.at == at && std::ranges::all_of(b.targets, [&](uint32_t t) { return funcs_.contains(t); });
        });
    };
    for (const auto& [start, f] : funcs_) {
        for (const uint32_t pc : f.itails)
            if (insn(pc).op == Op::braf && !to_functions(pc))
                out.push_back(std::format("{:08x}, in {:08x}: its labels weren't found", pc, start));
        for (const auto& [pc, allowed] : f.odd_tables) {
            const auto table = std::ranges::find(f.jtabs, pc, &JumpTable::at);
            out.push_back(std::format("{:08x}, in {:08x}: {} labels found, and {}", pc, start, table->targets.size(),
                                      allowed ? std::format("its compare allows {}", allowed) : "more may follow them"));
        }
    }
    return out;
}

void Cfg::find_suspects() {
    suspects_.clear();
    std::vector<Kind> code(boot_.image().size(), Kind::Unknown);
    for (const auto& [start, f] : funcs_)
        for (const uint32_t pc : f.insns) code[pc - boot_.base()] = code[pc + 1 - boot_.base()] = Kind::Code;
    for (const auto& [start, f] : funcs_) {
        const auto add = [&](std::string why) { suspects_.push_back({start, std::move(why)}); };
        for (const uint32_t a : f.bad) add(std::format("reaches {:08x}, which isn't an instruction or leaves the image", a));
        for (const uint32_t a : f.bad_slots) add(std::format("delayed branch at {:08x} has no legal delay slot", a));
        for (const uint32_t a : f.slot_targets) add(std::format("something branches to the delay slot at {:08x}", a));
        for (const uint32_t a : f.itails)
            if (insn(a).op == Op::braf) add(std::format("braf at {:08x} isn't a recognised jump table", a));
        for (const auto& [a, size] : f.literals)
            for (uint32_t i = 0; i < size; ++i)
                if (boot_.mapped(a + i) && code[a + i - boot_.base()] == Kind::Code) {
                    add(std::format("literal at {:08x} is also reached as code", a));
                    break;
                }
        if (f.falls_into && strong(f.origin)) add(std::format("runs into the function at {:08x}", f.falls_into));
    }
    std::ranges::sort(rejected_);
}

void Cfg::run() {
    starts_.clear();
    funcs_.clear();
    tried_.clear();
    rejected_.clear();
    add_start(boot_.entry(), Origin::Entry);
    if (build_) {
        // The known-build table's entries must name code in the image: one that doesn't (a typing
        // slip) would otherwise be dropped without a word, and its function never found.
        const auto entry = [&](uint32_t a, std::string_view what) {
            if (!in_image(a)) throw std::runtime_error(std::format("{} {:08x} isn't an instruction's address in the boot file", what, a));
            add_start(a, Origin::Entry);
        };
        if (build_->interrupt_entry) entry(build_->interrupt_entry, "KnownBuild::interrupt_entry");
        for (const uint32_t a : build_->extra_entries) entry(a, "KnownBuild::extra_entries:");
        for (const auto& table : build_->callback_tables)
            for (uint32_t i = 0; i < table.count; ++i) {
                const uint32_t at = table.address + i * table.stride;
                if (!boot_.mapped(at, 4))
                    throw std::runtime_error(std::format("KnownBuild::callback_tables: entry {} of the table at {:08x} ({:08x}) "
                                                         "is outside the boot file", i, table.address, at));
                // An entry outside the image (null: an empty slot) isn't code; add_start passes it by.
                add_start(guest_code_address(boot_.u32(at)), Origin::Entry);
            }
    }
    const auto seed = [&] {
        return seed_literals() || seed_data_pointers() || seed_gaps() || seed_stubs() || seed_inner_entries();
    };
    for (;;) {
        explore_all();
        if (seed()) continue;
        // A trial depends on the current function boundaries and on which of its
        // targets are known. Later discoveries can split a function and make a
        // previously rejected candidate valid (MSR's Street Racing callback).
        // Keep the cache while discovery progresses, then retry against the
        // settled graph. Any new starts require explore_all before trying again.
        tried_.clear();
        rejected_.clear();
        if (!seed()) break;
    }
    // A start that later evidence put inside this function's old range moved
    // its bound; explore_all has redone those. Starts with no function left
    // can't happen: every start is explored.
    find_suspects();
    settle_fp_exits();
}

// Exit modes to a fixed point: explore every function again with its callees'
// exit modes until none changes. A function whose exit mode isn't fully known
// leaves its callers' modes unknown after the call (they are then lifted with
// the mode read at run time).
//
// A round settles one more level of calls, so a chain of calls deeper than the rounds allowed
// used to be left part way, without a word: its outer callers lifted for a callee's exit mode
// that was no longer what that callee was found to return in. Now the rounds go on to a fixed
// point: freely for 64 rounds (calls nested that deep), then with each exit met with the one
// before, which can only lose what is known, so the rounds must end. That is safe, not exact: an
// exit met with the entry mode first assumed becomes unknown where they differ, and its callers
// are lifted with the mode read at run time (as recursion whose modes go round in a cycle is).
void Cfg::settle_fp_exits() {
    constexpr size_t kFreeRounds = 64;
    const size_t limit = kFreeRounds + 3 * funcs_.size() + 2;  // each met round drops a known bit, or settles
    for (size_t round = 0;; ++round) {
        std::map<uint32_t, std::pair<uint8_t, uint8_t>> exits;
        for (const auto& [start, f] : funcs_) {
            if (!f.fp_exit_seen) continue;
            uint8_t fp = f.fp_exit, known = f.fp_exit_known;
            if (round >= kFreeRounds) {  // met with the last round's (the entry mode where it had none)
                const auto it = fp_exits_.find(start);
                const auto [was, was_known] = it != fp_exits_.end() ? it->second : std::pair<uint8_t, uint8_t>{entry_mode_, kFpAll};
                known = static_cast<uint8_t>(known & was_known & ~(fp ^ was));
                fp = static_cast<uint8_t>(fp & known);
            }
            if (known != kFpAll || fp != entry_mode_) exits[start] = {fp, known};
        }
        if (exits == fp_exits_) return;
        if (round >= limit)
            throw std::runtime_error(std::format("the floating-point exit modes didn't settle in {} rounds", limit));
        fp_exits_ = std::move(exits);
        for (auto& [start, f] : funcs_) {
            const Origin origin = f.origin;  // explore doesn't know how a start was found
            f = explore(start, f.bound);
            f.origin = origin;
        }
    }
}

FpSummary Cfg::fp_summary() const {
    FpSummary t;
    for (const auto& [start, f] : funcs_) {
        if (!f.fp_modes.empty()) ++t.functions;
        if (f.changes_fp_mode) ++t.changers;
        t.instructions += f.fp_modes.size();
        t.unknown += f.fp_unknown.size();
        t.wrong += f.fp_wrong.size();
        t.leaks += f.fp_leaks.size();
        if (!f.fp_unknown.empty() || !f.fp_wrong.empty() || !f.fp_leaks.empty()) ++t.unproven_functions;
    }
    return t;
}

Coverage Cfg::coverage() const {
    Coverage c;
    if (funcs_.empty()) return c;
    const std::vector<Kind> kinds = claims();
    const uint32_t base = boot_.base();
    c.lo = funcs_.begin()->first;
    size_t last = 0;
    for (size_t i = 0; i < kinds.size(); ++i)
        if (kinds[i] != Kind::Unknown && kinds[i] != Kind::Unmapped) last = i + 1;
    c.hi = base + static_cast<uint32_t>((last + 1) & ~size_t(1));
    c.hi = std::min(c.hi, boot_.end());
    c.before = c.lo - base;
    c.after = boot_.end() - c.hi;
    // Addresses in the image that reached code holds in its literal pools.
    std::vector<uint32_t> references;
    for (const auto& [start, f] : funcs_)
        for (const auto& [a, size] : f.literals)
            if (size == 4 && boot_.mapped(a, 4)) {
                const uint32_t target = guest_code_address(boot_.u32(a));
                if (boot_.mapped(target)) references.push_back(target);
            }
    std::ranges::sort(references);
    references.erase(std::unique(references.begin(), references.end()), references.end());
    for (uint32_t a = c.lo; a < c.hi;) {
        const Kind k = kinds[a - base];
        if (k == Kind::Code) ++c.code, ++a;
        else if (k == Kind::Literal) ++c.literal, ++a;
        else if (k == Kind::Table) ++c.table, ++a;
        else if (k == Kind::Unmapped) ++c.unmapped, ++a;
        else {
            uint32_t e = a;
            while (e < c.hi && kinds[e - base] == Kind::Unknown) ++e;
            // An unclaimed run is padding if it is short and all zero words or nops.
            bool padding = e - a <= kMaxPadding;
            for (uint32_t w = a & ~1u; padding && w < e; w += 2)
                if (!boot_.mapped(w, 2) || !is_padding_word(boot_.u16(w))) padding = false;
            const auto referenced = std::ranges::upper_bound(references, e - 1) - std::ranges::lower_bound(references, a);
            // Inside a function's extent: bytes its code jumps over and never reaches.
            const auto owner = funcs_.upper_bound(a);
            const bool inside = owner != funcs_.begin() && e <= std::prev(owner)->second.end;
            if (padding) c.padding += e - a;
            else if (referenced == 0 && inside) c.dead += e - a;
            else if (referenced > 0) {
                c.data += e - a;
                ++c.data_runs;
                c.data_references += static_cast<uint64_t>(referenced);
            } else {
                c.unknown += e - a;
                c.unknown_spans.emplace_back(a, e);
            }
            a = e;
        }
    }
    return c;
}

std::string Cfg::summary() const {
    std::array<size_t, 6> by_origin{};
    size_t insns = 0, slots = 0, literals = 0, calls = 0, icalls = 0, tails = 0, itails = 0, tables = 0, entries = 0;
    for (const auto& [start, f] : funcs_) {
        ++by_origin[static_cast<size_t>(f.origin)];
        insns += f.insns.size();
        slots += f.slots.size();
        literals += f.literals.size();
        calls += f.calls.size();
        icalls += f.icalls.size();
        tails += f.tails.size();
        itails += f.itails.size();
        tables += f.jtabs.size();
        for (const JumpTable& t : f.jtabs) entries += t.targets.size();
    }
    std::string s = std::format("{} functions:", funcs_.size());
    for (size_t i = 0; i < by_origin.size(); ++i)
        s += std::format(" {} by {}{}", by_origin[i], origin_name(static_cast<Origin>(i)), i + 1 < by_origin.size() ? "," : "\n");
    s += std::format("{} instructions ({} in delay slots), {} literals\n", insns, slots, literals);
    s += std::format("calls: {} direct, {} indirect; tail calls: {} direct, {} indirect or unresolved\n", calls, icalls,
                     tails, itails);
    s += std::format("{} jump tables, {} entries\n", tables, entries);
    s += std::format("{} suspects; {} weak candidates rejected\n", suspects_.size(), rejected_.size());
    const FpSummary fp = fp_summary();
    s += std::format("floating point: {} functions use it, {} change the mode; {} mode-dependent instructions, "
                     "{} with the mode unproven, {} in the wrong precision; {} places leave a function in another mode\n",
                     fp.functions, fp.changers, fp.instructions, fp.unknown, fp.wrong, fp.leaks);
    const Coverage c = coverage();
    const uint64_t extent = c.hi - c.lo - c.unmapped;
    s += std::format("code extent {:08x}-{:08x} ({} bytes): code {} ({}), literal {}, table {}, padding {}, "
                     "data {} in {} runs ({} references), dead {}, unknown {} ({})\n",
                     c.lo, c.hi, extent, c.code, percent(c.code, extent, 2), c.literal, c.table, c.padding, c.data,
                     c.data_runs, c.data_references, c.dead, c.unknown, percent(c.unknown, extent, 2));
    if (c.unmapped) s += std::format("{} unmapped bytes between image segments\n", c.unmapped);
    s += std::format("outside it: {} bytes before, {} after (not classified)\n", c.before, c.after);
    return s;
}

std::string Cfg::to_json() const {
    const auto list = [](const auto& v) {
        std::string s = "[";
        bool first = true;
        for (const uint32_t a : v) {
            s += std::format("{}\"{:08x}\"", first ? "" : ", ", a);
            first = false;
        }
        return s + "]";
    };
    const auto pairs = [](const std::map<uint32_t, uint32_t>& m) {
        std::string s = "[";
        bool first = true;
        for (const auto& [a, b] : m) {
            s += std::format("{}[\"{:08x}\", \"{:08x}\"]", first ? "" : ", ", a, b);
            first = false;
        }
        return s + "]";
    };
    std::string j = "{\n  \"functions\": [\n";
    size_t i = 0;
    for (const auto& [start, f] : funcs_) {
        j += std::format("    {{\"start\": \"{:08x}\", \"end\": \"{:08x}\", \"origin\": \"{}\", \"instructions\": {}, "
                         "\"returns\": {}, \"calls\": {}, \"tails\": {}, \"icalls\": {}, \"itails\": {}, \"tables\": [",
                         f.start, f.end, origin_name(f.origin), f.insns.size(), f.returns, pairs(f.calls),
                         pairs(f.tails), list(f.icalls), list(f.itails));
        for (size_t t = 0; t < f.jtabs.size(); ++t)
            j += std::format("{}{{\"at\": \"{:08x}\", \"table\": \"{:08x}\", \"targets\": {}}}", t ? ", " : "",
                             f.jtabs[t].at, f.jtabs[t].table, list(f.jtabs[t].targets));
        j += std::format("]{}}}{}\n", f.falls_into ? std::format(", \"falls_into\": \"{:08x}\"", f.falls_into) : "",
                         ++i < funcs_.size() ? "," : "");
    }
    j += "  ],\n  \"suspects\": [\n";
    for (size_t k = 0; k < suspects_.size(); ++k)
        j += std::format("    {{\"start\": \"{:08x}\", \"why\": \"{}\"}}{}\n", suspects_[k].start, suspects_[k].why,
                         k + 1 < suspects_.size() ? "," : "");
    j += std::format("  ],\n  \"rejected\": {}\n}}\n", list(rejected_));
    return j;
}

}  // namespace qilin
