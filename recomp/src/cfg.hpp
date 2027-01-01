// Function discovery and control-flow recovery for SH-4 code in a flat boot
// file.
//
// What makes this harder than on the sister projects' consoles: the boot
// file has no sections, so nothing says where code is; every function keeps
// its constants in a literal pool beside it, so code and data alternate; and
// most calls go through a register loaded from that pool (`mov.l L,r3` ...
// `jsr @r3`), so finding call targets takes constant propagation. What makes
// it easier: every instruction is one aligned 16-bit word, and a compiler's
// functions are contiguous.
//
// Nothing here sweeps the image linearly for code: data decodes as
// instructions too often for that to be evidence. Code is only what can be
// reached.
//
// Pipeline:
//   1. Explore from the entry point by recursive descent. Inside a function,
//      registers holding known constants are tracked along every path (a
//      forward dataflow, values that differ where paths join are dropped), so
//      `jsr @rN`, `jmp @rN`, `bsrf rN` and `braf rN` with a constant operand
//      have a known target. Call and tail-call targets become function
//      starts. Repeat until nothing changes. This is the strong evidence.
//   2. Weaker evidence, each candidate explored on trial and kept only if
//      it is clean (below), then step 1 again, until nothing changes:
//        - a longword that reached code loads from its literal pool and that
//          points into the image (a callback, or a call the dataflow lost);
//        - a longword anywhere in unclaimed bytes (a table of function
//          pointers in data) that points at the first unclaimed word after
//          claimed bytes: the pointer and the boundary together;
//        - the first unclaimed word after a function and its pool (the
//          next function, when nothing reached calls it by a constant);
//        - last, a longword in reached code's pools that points at an
//          instruction inside a known function (a callback the program
//          stores, or a routine's second entry): the function is split
//          there when the split changes nothing it does (Cfg::splittable).
//          A candidate calling or jumping into such a point is kept too.
//      Once discovery settles, retry rejected candidates against the new
//      boundaries and known targets; repeat if that reveals more functions.
//   3. Accounting: every byte from the first function to the end of the
//      last is code, literal, jump table, padding or unknown.
//
// A function explored on trial is clean if every path ends (returns, jumps
// or tail-calls), it reaches no word that isn't an instruction, breaks no
// delay-slot rule, and neither its code nor its literals overlap what
// accepted functions already claim.
//
// Delay slots: a delayed branch and the instruction after it are one unit.
// The slot's instruction must exist and must not be one the CPU refuses
// there. A branch whose target is a delay slot is recorded, not followed
// silently.
//
// One bounded Hitachi switch has this shape:
//     mov #N,r1 ; cmp/hs r1,r0 ; bf L ; bra default ; <slot>
//       (or: bt default; or: bf L ; mov.l D,r0 ; jmp @r0 ; <slot>)
//  L: shll r0 ; mov r0,r1 ; mova table,r0 ; mov.w @(r0,r1),r0 ; braf r0 ; <slot>
// The bound gives N word offsets from the braf's PC + 4. Other recognised
// forms use a separate index register, byte offsets, or absolute addresses.
// Jumps whose targets cannot be established are recorded as unresolved.
#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "bootfile.hpp"
#include "decoder.hpp"

namespace qilin {

struct JumpTable {
    uint32_t at = 0;                // the braf (or jmp)
    uint32_t table = 0;             // table address
    std::vector<uint32_t> targets;  // in index order
    uint32_t entry = 2;             // data bytes per entry, zero for an executable branch table
    uint32_t compare = 0;           // where its length was read from the table itself: the compare that bounds the index
    bool whole = true;              // and nothing but padding is left between the labels read and the code after them
    uint32_t end() const { return table + entry * static_cast<uint32_t>(targets.size()); }
};

// How a function was found, strongest evidence first.
enum class Origin : uint8_t { Entry, Call, TailCall, Literal, DataPointer, Gap };
const char* origin_name(Origin o);
inline bool strong(Origin o) { return o <= Origin::TailCall; }

// The FPSCR bits that change what floating-point instructions mean.
enum : uint8_t {
    kFpPr = 1,  // PR: double precision
    kFpSz = 2,  // SZ: fmov moves 64 bits
    kFpFr = 4,  // FR: the register banks are swapped
    kFpAll = 7,
};

struct Function {
    uint32_t start = 0;
    uint32_t bound = 0;             // next known start (or the image's end) when explored
    uint32_t end = 0;               // one past the highest reachable instruction
    Origin origin = Origin::Call;
    bool arbitrary_fp_entry = false;  // FPSCR is inherited from the interrupted code or caller
    std::vector<uint32_t> insns;    // reachable instruction addresses, sorted (delay slots included)
    std::set<uint32_t> slots;       // those that are delay slots
    std::set<uint32_t> leaders;     // basic-block starts
    std::map<uint32_t, uint32_t> literals;  // address -> size (2 or 4) of each PC-relative literal read
    std::set<uint32_t> movas;       // addresses `mova` takes that aren't jump tables
    std::map<uint32_t, uint32_t> calls;     // call site -> target (bsr, or jsr/bsrf with a constant operand)
    std::map<uint32_t, uint32_t> tails;     // branch or jump site -> target in another function
    std::map<uint32_t, uint32_t> jump_returns; // jump site -> in-function resume address from manually prepared PR
    uint32_t falls_into = 0;        // next function that execution runs into, if any
    std::vector<uint32_t> icalls;   // jsr/bsrf through a register that isn't constant: indirect calls
    std::vector<uint32_t> itails;   // jmp/braf likewise: indirect tail calls, or a jump table not recognised
    std::vector<JumpTable> jtabs;
    std::map<uint32_t, uint32_t> odd_tables;  // braf -> entries its compare allows, where the table found has another number (0: not known, and there may be more)
    std::map<uint32_t, uint32_t> jumps;  // constant jmp/braf followed inside the function: pc -> target (cached)
    std::vector<uint32_t> bad;      // reached a word that isn't an instruction, or left the image
    std::vector<uint32_t> bad_slots;      // delayed branches whose slot is missing or illegal there
    std::vector<uint32_t> slot_targets;   // delay slots that something branches to
    // Floating-point mode. Every function is taken to be entered with the
    // program's mode (PR, SZ and FR clear); each is checked to leave in it.
    std::vector<std::pair<uint32_t, uint8_t>> fp_modes;  // mode-dependent instruction -> bits | known bits << 4
    std::vector<uint32_t> fp_unknown;  // ... where a bit its meaning depends on isn't proven
    std::vector<uint32_t> fp_wrong;    // ... defined in one precision only, reached in the other
    std::vector<uint32_t> fp_leaks;    // calls and tail calls made in a mode other than the entry mode
    // The mode it returns in (the meet over its returns and tail calls): bits | known bits << 4.
    // Callers go on in it after a direct call; most functions return in the entry mode.
    std::set<uint32_t> derefs;  // constants code reads or writes through (pointers to data)
    uint8_t fp_exit = 0, fp_exit_known = 0;
    bool fp_exit_seen = false;
    bool changes_fp_mode = false;      // writes FPSCR, or has fschg or frchg
    bool returns = false;           // some path ends in rts or rte
    uint32_t bytes() const { return 2 * static_cast<uint32_t>(insns.size()); }
    bool clean() const { return bad.empty() && bad_slots.empty() && slot_targets.empty(); }
};

struct Suspect {
    uint32_t start = 0;
    std::string why;
};

// What each byte between the first function and the end of the last is.
//   code     an instruction some function reaches (or its delay slot);
//   literal  read PC-relative by reached code, or addressed by its `mova`;
//   table    a jump table;
//   padding  unclaimed zero words or nops, at most 32 bytes in a run;
//   data     an unclaimed run that reached code points into: at least one
//            longword in a literal pool holds an address inside it. The
//            whole run is counted, on the strength of that reference and of
//            no function having been found in it;
//   dead     an unclaimed run inside a function's extent that nothing
//            refers to: bytes the function's code jumps over and never
//            reaches;
//   unknown  anything else. Done means unknown == 0.
struct Coverage {
    uint32_t lo = 0, hi = 0;
    uint64_t code = 0, literal = 0, table = 0, padding = 0, data = 0, dead = 0, unknown = 0;
    uint64_t data_runs = 0, data_references = 0;  // runs counted as data, and the addresses pointing into them
    uint64_t before = 0, after = 0;  // image bytes outside [lo, hi): not classified
    uint64_t unmapped = 0;  // address space between loaded image segments
    std::vector<std::pair<uint32_t, uint32_t>> unknown_spans;  // [lo, hi)
};

struct FpSummary {
    uint64_t functions = 0, changers = 0, instructions = 0, unknown = 0, wrong = 0, leaks = 0;
    uint64_t unproven_functions = 0;  // functions with any of the last three
};

// part / whole as a percentage with `decimals` places, in integer arithmetic,
// so reports are identical on every host.
std::string percent(uint64_t part, uint64_t whole, int decimals);

// Which of PR, SZ and FR an instruction's meaning depends on (kFpPr | kFpSz | kFpFr).
uint8_t fp_needs(const sh4::Insn& in);
// The value PR must have for an instruction defined in one precision only: 0, 1, or -1 for either.
int fp_required_pr(sh4::Op op);

class Cfg {
public:
    explicit Cfg(const BootFile& boot);
    // An unchecked build, with what was found of it (qilin lift --unchecked); `build` is kept.
    Cfg(const BootFile& boot, const KnownBuild& build);
    void run();

    const BootFile& boot() const { return boot_; }
    uint8_t entry_mode() const { return entry_mode_; }  // the floating-point mode every function is entered with
    const std::map<uint32_t, Function>& functions() const { return funcs_; }
    uint32_t setjmp() const { return setjmp_; }
    const std::vector<Suspect>& suspects() const { return suspects_; }
    const std::vector<uint32_t>& rejected() const { return rejected_; }  // weak candidates that weren't clean
    Coverage coverage() const;
    FpSummary fp_summary() const;
    std::string summary() const;
    std::string to_json() const;

    // Decoded word at an address (invalid outside the image or at an odd address).
    sh4::Insn insn(uint32_t a) const;

    // After run(): what a trial of `a` as a function start finds, and why it
    // would or wouldn't be accepted on weak evidence. For `qilin trial`.
    std::string trial(uint32_t a) const;

    // Explores one function without changing anything: for tests and tools.
    Function explore(uint32_t start, uint32_t bound) const;

private:
    enum class Kind : uint8_t { Unknown, Code, Literal, Table, Unmapped };

    bool in_image(uint32_t a) const { return boot_.mapped(a, 2) && !(a & 1); }
    uint32_t bound_of(uint32_t start) const;
    bool add_start(uint32_t a, Origin o);
    bool explore_all();
    void claim(const Function& f, std::vector<Kind>& kinds) const;
    std::vector<Kind> claims() const;
    // `pointed`: a pointer names it (a literal, or a longword in data), not only its place.
    bool acceptable(const Function& f, const std::vector<Kind>& kinds, bool pointed = false) const;
    // A literal pointing at a few unclaimed instructions that branch or fall straight into known
    // code: one of several entry stubs (`bra common; mov #n,r4`, the task entries at 0x8C131908,
    // and `mov #7,r4` falling into the common code). Accepting it makes the code it goes into a
    // function of its own, splitting the function that had it.
    bool acceptable_stub(uint32_t c, const std::vector<Kind>& kinds) const;
    bool targets_acceptable(const Function& f, const std::vector<Kind>& kinds) const;
    // A call target inside a known function's code that can be an entry of its own: an
    // instruction of that function (not a delay slot) right after a delayed rts/bra/jmp/braf and
    // its slot, or right after an epilogue (a function falling into the one it tail-calls), or
    // any point the function can be split at without a change (splittable).
    // The game's 0x8C0AEA42 and 0x8C053106, called only from code found through data.
    bool hidden_entry(uint32_t t) const;
    // Can the function whose code holds `t` be split there, `t` becoming a function of its own,
    // with nothing it does changed? Its two parts, explored apart, must together be exactly
    // what it was: the same instructions, literals, calls, tail calls, jump tables and
    // floating-point modes, with the only new edges from the first part going to `t` (they
    // become tail calls to it, a call and a return), none from the second back into the first,
    // and the floating-point mode proven to be the entry mode wherever control crosses to `t`.
    // An edge crossing forward to another point makes that point a cut too; one crossing back
    // (a loop) refuses the split. A function the known-build table names (a range, a
    // replacement, a wrapper, setjmp), a caller of setjmp, one entered in an inherited
    // floating-point mode (the exception entry), or a jump's resume address is never split.
    bool splittable(uint32_t t) const;
    // `lds.l @r15+,pr` then only pops of saved registers, ending just before `t`.
    bool epilogue_before(uint32_t t) const;
    // Does `f` run straight into the next function with everything as its own caller left it: the
    // stack where it was, PR restored after any calls, r8-r14 kept? Then it is a function that
    // sets the next one's arguments and tail-calls it by falling in, whatever comes after its
    // epilogue (Metropolis Street Racer's 0x8C0657D4: calls, `lds.l @r15+,pr`, two loads from
    // memory into r4 and r5) and however long it is (0x8C06DA60, with no frame at all).
    bool enters_next_as_called(const Function& f) const;
    bool seed_literals();
    bool uses_unset_address(uint32_t start) const;
    bool seed_stubs();
    // Longwords reached code loads from its pools that point at an instruction inside a known
    // function, past its start: an entry the program keeps a pointer to (a callback stored in an
    // object, a routine's second entry), which nothing calls directly. Each becomes a function
    // where the split is splittable; otherwise an indirect call to it would stop the game.
    bool seed_inner_entries();
    bool seed_gaps();
    bool seed_data_pointers();
    void find_suspects();
public:
    // The switches that would stop the game when reached: a braf whose labels weren't found, and a
    // table with another length than its compare says. A line each. (A known build's
    // branches_to_functions are none, if every target is a function.)
    std::vector<std::string> blind_switches() const;

private:
    bool resolve_table(uint32_t at, JumpTable& out) const;
    bool resolve_indexed_table(uint32_t at, JumpTable& out) const;
    bool resolve_unbounded_table(uint32_t at, JumpTable& out) const;
    bool resolve_branch_table(uint32_t at, JumpTable& out) const;
    // A table of absolute addresses jumped through: mov.l Ltab,rT; mov.l @(r0,rT),rT; [one
    // instruction]; jmp @rT, its entries pointing just after the jmp, before the table (the C
    // library's unrolled copies, entered part-way: Duff's device).
    bool resolve_address_table(uint32_t at, JumpTable& out) const;

    const BootFile& boot_;
    const KnownBuild* build_;
    uint32_t setjmp_;  // the known build's, or the one find_setjmp finds (0: none)
    uint8_t entry_mode_ = 0;             // FPSCR.PR, SZ, FR every function is entered with
    // Each function's exit mode, as explore found it last (start -> bits, known bits): callers go on
    // in it after a direct call. Settled by run(), to a fixed point.
    std::map<uint32_t, std::pair<uint8_t, uint8_t>> fp_exits_;
    void settle_fp_exits();
    std::vector<sh4::Insn> decoded_;     // one per word of the image
    std::map<uint32_t, Origin> starts_;  // every known function start
    std::map<uint32_t, Function> funcs_;
    std::set<uint32_t> tried_;           // weak candidates already tried
    std::vector<uint32_t> rejected_;
    std::vector<Suspect> suspects_;
};

}  // namespace qilin
