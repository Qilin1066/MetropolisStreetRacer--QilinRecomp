// Small programs written for the lifters' run-time test (lifted_test.cpp): SH-4 code for
// `qilin lift` and ARM code for `qilin armlift`, assembled here by hand, lifted at build time
// and run in CI with no game files (after Toy Commander--QilinRecomp's qilin_lift_tests, and
// ApbArcade's lifter checks). lift_fixture.cpp writes the two images; the test loads the same
// images into guest memory and calls the lifted functions by the addresses given here.
//
// Each function is short and computes something the test works out again in plain C++.
// Encodings are from the SH7750 programming manual and the ARM7 data sheet; `qilin disasm`
// and `qilin armdis` show the images as the decoders read them.
#pragma once

#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace qilin::lift_test {

// ---------------------------------------------------------------- SH-4

struct Sh4Program {
    static constexpr uint32_t kBase = 0x8C010000u;  // where a boot file is loaded
    std::vector<uint8_t> bytes;
    std::map<std::string, uint32_t> at;  // a function's address, by name
};

class Sh4Asm {
public:
    void w(unsigned word) { words_.push_back(static_cast<uint16_t>(word)); }
    // An instruction with register fields: base | n << 8 | m << 4.
    void nm(unsigned base, unsigned rn, unsigned rm) { w(base | rn << 8 | rm << 4); }
    void n(unsigned base, unsigned reg) { w(base | reg << 8); }
    void label(const std::string& name) { labels_[name] = here(); }
    void function(const std::string& name) {
        align();
        label(name);
        functions_.push_back(name);
    }
    // Branches (8-bit: bt 0x8900, bf 0x8B00, bt/s 0x8D00, bf/s 0x8F00; 12-bit: bra 0xA000, bsr 0xB000).
    void b8(unsigned base, const std::string& to) { fixes_.push_back({words_.size(), to, 8}), w(base); }
    void b12(unsigned base, const std::string& to) { fixes_.push_back({words_.size(), to, 12}), w(base); }
    // mov.l @(disp,pc),Rn: a longword of the pool.
    void literal(unsigned reg, const std::string& name) { fixes_.push_back({words_.size(), name, 0}), w(0xD000u | reg << 8); }
    void align() {
        if (words_.size() & 1u) w(0x0009);
    }
    // A pool longword holding a value, or a label's address.
    void pool(const std::string& name, uint32_t value) {
        align();
        label(name);
        w(value & 0xFFFFu), w(value >> 16);
    }
    void pool_address(const std::string& name, const std::string& of) {
        align();
        label(name);
        address_fixes_.push_back({words_.size(), of});
        w(0), w(0);
    }

    Sh4Program finish() {
        const auto target = [&](const std::string& name) {
            const auto it = labels_.find(name);
            if (it == labels_.end()) throw std::logic_error("no label " + name);
            return it->second;
        };
        for (const Fix& f : fixes_) {
            const uint32_t pc = static_cast<uint32_t>(f.word * 2), to = target(f.label);
            if (f.bits == 0) {
                const uint32_t from = (pc + 4) & ~3u;
                if (to < from || (to - from) % 4 || (to - from) / 4 > 255) throw std::logic_error("literal out of reach: " + f.label);
                words_[f.word] = static_cast<uint16_t>(words_[f.word] | (to - from) / 4);
            } else {
                const int32_t d = (static_cast<int32_t>(to) - static_cast<int32_t>(pc + 4)) / 2;
                const int32_t limit = 1 << (f.bits - 1);
                if (d < -limit || d >= limit) throw std::logic_error("branch out of reach: " + f.label);
                words_[f.word] = static_cast<uint16_t>(words_[f.word] | (static_cast<uint32_t>(d) & ((1u << f.bits) - 1)));
            }
        }
        for (const auto& [word, of] : address_fixes_) {
            const uint32_t a = Sh4Program::kBase + target(of);
            words_[word] = static_cast<uint16_t>(a), words_[word + 1] = static_cast<uint16_t>(a >> 16);
        }
        Sh4Program p;
        for (const uint16_t word : words_) p.bytes.push_back(static_cast<uint8_t>(word)), p.bytes.push_back(static_cast<uint8_t>(word >> 8));
        for (const std::string& name : functions_) p.at[name] = Sh4Program::kBase + target(name);
        return p;
    }

private:
    uint32_t here() const { return static_cast<uint32_t>(words_.size() * 2); }
    struct Fix {
        size_t word;
        std::string label;
        unsigned bits;  // 8 or 12: a branch; 0: a literal load
    };
    std::vector<uint16_t> words_;
    std::map<std::string, uint32_t> labels_;
    std::vector<std::string> functions_;
    std::vector<Fix> fixes_;
    std::vector<std::pair<size_t, std::string>> address_fixes_;
};

inline Sh4Program sh4_program() {
    Sh4Asm a;
    constexpr unsigned kNop = 0x0009, kRts = 0x000B;
    // The entry calls every function, which is how the analysis finds them (the test calls each
    // by its address instead).
    static constexpr const char* kFunctions[] = {"sum", "multiply", "divide", "shifts", "memory", "calls", "slots", "carry",
                                                 "floats", "vectors", "doubles"};
    for (const char* name : kFunctions) a.b12(0xB000, name), a.w(kNop);
    a.w(kRts), a.w(kNop);

    // sum: r0 = 1 + 2 + ... + r4 (r4 at least 1), a counted loop.
    a.function("sum");
    a.w(0xE000);          // mov #0,r0
    a.label("sum_loop");
    a.nm(0x300C, 0, 4);   // add r4,r0
    a.n(0x4010, 4);       // dt r4
    a.b8(0x8B00, "sum_loop");  // bf
    a.w(kRts), a.w(kNop);

    // multiply: r4 x r5: the signed 64-bit product in r0 (high) and r1, the low word of mul.l in
    // r2, the high word of the unsigned product in r3.
    a.function("multiply");
    a.nm(0x300D, 4, 5);   // dmuls.l r5,r4
    a.n(0x000A, 0);       // sts mach,r0
    a.n(0x001A, 1);       // sts macl,r1
    a.nm(0x0007, 4, 5);   // mul.l r5,r4
    a.n(0x001A, 2);       // sts macl,r2
    a.nm(0x3005, 4, 5);   // dmulu.l r5,r4
    a.n(0x000A, 3);       // sts mach,r3
    a.w(kRts), a.w(kNop);

    // divide: r0 = r4 / r5, a 32-bit dividend by a 16-bit divisor (r4 below r5 << 16), by the
    // manual's sixteen div1 steps.
    a.function("divide");
    a.nm(0x6003, 0, 5);   // mov r5,r0
    a.n(0x4028, 0);       // shll16 r0
    a.nm(0x6003, 1, 4);   // mov r4,r1
    a.w(0x0019);          // div0u
    for (int step = 0; step < 16; ++step) a.nm(0x3004, 1, 0);  // div1 r0,r1
    a.n(0x4024, 1);       // rotcl r1
    a.nm(0x600D, 0, 1);   // extu.w r1,r0
    a.w(kRts), a.w(kNop);

    // shifts: r4 shifted by r5 (signed: left or right): arithmetic in r0, logical in r1; r4
    // rotated left through a set T in r2, the bit that fell out in r3; r4's halves swapped plus
    // its low byte sign-extended in r6.
    a.function("shifts");
    a.nm(0x6003, 0, 4);   // mov r4,r0
    a.nm(0x400C, 0, 5);   // shad r5,r0
    a.nm(0x6003, 1, 4);   // mov r4,r1
    a.nm(0x400D, 1, 5);   // shld r5,r1
    a.nm(0x6003, 2, 4);   // mov r4,r2
    a.w(0x0018);          // sett
    a.n(0x4024, 2);       // rotcl r2
    a.n(0x0029, 3);       // movt r3
    a.nm(0x6009, 6, 4);   // swap.w r4,r6
    a.nm(0x600E, 7, 4);   // exts.b r4,r7
    a.nm(0x300C, 6, 7);   // add r7,r6
    a.w(kRts), a.w(kNop);

    // memory: copies r6 longwords from r4 to r5; then the first byte of the last one read back
    // sign-extended over the last longword written, and its first word, sign-extended, two
    // longwords further on.
    a.function("memory");
    a.label("memory_loop");
    a.nm(0x6006, 0, 4);   // mov.l @r4+,r0
    a.nm(0x2002, 5, 0);   // mov.l r0,@r5
    a.w(0x7504);          // add #4,r5
    a.n(0x4010, 6);       // dt r6
    a.b8(0x8B00, "memory_loop");  // bf
    a.w(0xE0FC);          // mov #-4,r0
    a.nm(0x000C, 1, 4);   // mov.b @(r0,r4),r1
    a.nm(0x000D, 2, 4);   // mov.w @(r0,r4),r2
    a.nm(0x2006, 5, 1);   // mov.l r1,@-r5
    a.w(0x1522);          // mov.l r2,@(8,r5)
    a.w(kRts), a.w(kNop);

    // calls: r0 = 3 * r4 + 3 * r5: a bsr whose delay slot saves an argument, a jsr through the
    // literal pool, PR and r8 kept on the stack. triple returns with its last add in the slot.
    a.function("calls");
    a.n(0x4022, 15);      // sts.l pr,@-r15
    a.nm(0x2006, 15, 8);  // mov.l r8,@-r15
    a.b12(0xB000, "triple");  // bsr
    a.nm(0x6003, 8, 5);   // (slot) mov r5,r8
    a.nm(0x6003, 4, 8);   // mov r8,r4
    a.nm(0x6003, 8, 0);   // mov r0,r8
    a.literal(1, "triple_address");  // mov.l triple_address,r1
    a.n(0x400B, 1);       // jsr @r1
    a.w(kNop);
    a.nm(0x300C, 0, 8);   // add r8,r0
    a.nm(0x6006, 8, 15);  // mov.l @r15+,r8
    a.n(0x4026, 15);      // lds.l @r15+,pr
    a.w(kRts), a.w(kNop);
    a.pool_address("triple_address", "triple");
    a.function("triple");
    a.nm(0x6003, 0, 4);   // mov r4,r0
    a.nm(0x300C, 0, 4);   // add r4,r0
    a.w(kRts);
    a.nm(0x300C, 0, 4);   // (slot) add r4,r0

    // slots: delayed conditional branches, taken and not: 27 for zero, 37 for a positive r4, 17
    // for a negative one.
    a.function("slots");
    a.w(0xE000);          // mov #0,r0
    a.nm(0x2008, 4, 4);   // tst r4,r4
    a.b8(0x8D00, "slots_zero");  // bt/s
    a.w(0x7001);          // (slot) add #1,r0
    a.w(0x700A);          // add #10,r0
    a.label("slots_zero");
    a.n(0x4011, 4);       // cmp/pz r4
    a.b8(0x8F00, "slots_negative");  // bf/s
    a.w(0x7002);          // (slot) add #2,r0
    a.w(0x7014);          // add #20,r0
    a.label("slots_negative");
    a.w(kRts);
    a.w(0x7004);          // (slot) add #4,r0

    // carry: the 64-bit sum of r4:r5 and r6:r7 (high:low) in r0:r1 and its carry out in r2;
    // whether r0 is at least r1 (unsigned) in r3 and greater (signed) in r6; -r1 in r7.
    a.function("carry");
    a.w(0x0008);          // clrt
    a.nm(0x300E, 5, 7);   // addc r7,r5
    a.nm(0x300E, 4, 6);   // addc r6,r4
    a.n(0x0029, 2);       // movt r2
    a.nm(0x6003, 0, 4);   // mov r4,r0
    a.nm(0x6003, 1, 5);   // mov r5,r1
    a.nm(0x3002, 0, 1);   // cmp/hs r1,r0
    a.n(0x0029, 3);       // movt r3
    a.nm(0x3007, 0, 1);   // cmp/gt r1,r0
    a.n(0x0029, 6);       // movt r6
    a.nm(0x600B, 7, 1);   // neg r1,r7
    a.w(kRts), a.w(kNop);

    // floats: a, b, c, d at r4, single precision. Written from r5: b + a, c * d, c / b,
    // a * b + d (fused), sqrt(c), -(float)(int)(c * d). r0: (int)(c * d); r1: whether b > a.
    a.function("floats");
    for (unsigned i = 0; i < 4; ++i) a.nm(0xF009, i, 4);  // fmov.s @r4+,fr<i>
    const auto store = [&](unsigned fr) {
        a.nm(0xF00A, 5, fr);  // fmov.s fr<n>,@r5
        a.w(0x7504);          // add #4,r5
    };
    a.nm(0xF00C, 4, 1), a.nm(0xF000, 4, 0), store(4);  // fmov fr1,fr4 ; fadd fr0,fr4
    a.nm(0xF00C, 5, 2), a.nm(0xF002, 5, 3), store(5);  // fmov fr2,fr5 ; fmul fr3,fr5
    a.nm(0xF00C, 6, 2), a.nm(0xF003, 6, 1), store(6);  // fmov fr2,fr6 ; fdiv fr1,fr6
    a.nm(0xF00C, 7, 3), a.nm(0xF00E, 7, 1), store(7);  // fmov fr3,fr7 ; fmac fr0,fr1,fr7
    a.nm(0xF00C, 8, 2), a.n(0xF06D, 8), store(8);      // fmov fr2,fr8 ; fsqrt fr8
    a.n(0xF03D, 5);       // ftrc fr5,fpul
    a.n(0x005A, 0);       // sts fpul,r0
    a.n(0xF02D, 9);       // float fpul,fr9
    a.n(0xF04D, 9);       // fneg fr9
    store(9);
    a.nm(0xF005, 1, 0);   // fcmp/gt fr0,fr1
    a.n(0x0029, 1);       // movt r1
    a.w(kRts), a.w(kNop);

    // vectors: a 4x4 matrix (column-major) and a vector at r4, an angle in r6. Written from r5:
    // the vector's inner product with itself (fipr), the matrix times the vector (ftrv), the
    // angle's sine and cosine (fsca), and 1 / sqrt of the inner product (fsrra).
    a.function("vectors");
    a.w(0xFBFD);          // frchg
    for (unsigned i = 0; i < 16; ++i) a.nm(0xF009, i, 4);  // fmov.s @r4+,fr<i>: XMTRX
    a.w(0xFBFD);          // frchg
    for (unsigned i = 4; i < 8; ++i) a.nm(0xF009, i, 4);   // fv4: the vector
    for (unsigned i = 0; i < 4; ++i) a.nm(0xF00C, 8 + i, 4 + i);  // fmov: fv8 = fv4
    a.w(0xF9ED);          // fipr fv4,fv8
    store(11);
    a.nm(0xF00C, 2, 11);  // fmov fr11,fr2
    a.w(0xF5FD);          // ftrv xmtrx,fv4
    for (unsigned i = 4; i < 8; ++i) store(i);
    a.n(0xF07D, 2);       // fsrra fr2
    a.n(0x405A, 6);       // lds r6,fpul
    a.w(0xF0FD);          // fsca fpul,dr0
    store(0), store(1), store(2);
    a.w(kRts), a.w(kNop);

    // doubles: the compiler's change of precision around double arithmetic. The single at r4 as
    // a double, times itself, plus itself, back to single at r5; FPSCR as it was.
    a.function("doubles");
    a.nm(0xF008, 0, 4);   // fmov.s @r4,fr0
    a.n(0xF01D, 0);       // flds fr0,fpul
    a.n(0x006A, 0);       // sts fpscr,r0
    a.literal(1, "doubles_pr");  // mov.l doubles_pr,r1
    a.nm(0x200B, 0, 1);   // or r1,r0
    a.n(0x406A, 0);       // lds r0,fpscr
    a.w(0xF2AD);          // fcnvsd fpul,dr2
    a.nm(0xF00C, 4, 2);   // fmov dr2,dr4 (two 32-bit moves with SZ clear: the pair's halves)
    a.nm(0xF00C, 5, 3);
    a.nm(0xF002, 4, 2);   // fmul dr2,dr4
    a.nm(0xF000, 4, 2);   // fadd dr2,dr4
    a.w(0xF4BD);          // fcnvds dr4,fpul
    a.n(0x006A, 0);       // sts fpscr,r0
    a.literal(1, "doubles_single");  // mov.l doubles_single,r1
    a.nm(0x2009, 0, 1);   // and r1,r0
    a.n(0x406A, 0);       // lds r0,fpscr
    a.n(0xF00D, 1);       // fsts fpul,fr1
    a.nm(0xF00A, 5, 1);   // fmov.s fr1,@r5
    a.w(kRts), a.w(kNop);
    a.pool("doubles_pr", 0x00080000u);
    a.pool("doubles_single", 0xFFF7FFFFu);
    return a.finish();
}

// ---------------------------------------------------------------- ARM (the sound CPU: ARM7DI, no Thumb, ARMv3)

struct ArmProgram {
    std::vector<uint8_t> bytes;
    std::map<std::string, uint32_t> at;  // the vector each function is entered through
};

class ArmAsm {
public:
    enum Cond : uint32_t { kEq = 0, kNe = 1, kHi = 8, kLs = 9, kGt = 12, kLe = 13, kAl = 14 };
    enum Op : uint32_t { kAnd, kEor, kSub, kRsb, kAdd, kAdc, kSbc, kRsc, kTst, kTeq, kCmp, kCmn, kOrr, kMov, kBic, kMvn };
    void w(uint32_t word) { words_.push_back(word); }
    uint32_t here() const { return static_cast<uint32_t>(words_.size() * 4); }
    void label(const std::string& name) { labels_[name] = here(); }
    // Data processing: an immediate (rotation 0), a register shifted by a constant, or by a register.
    void imm(Op op, bool s, unsigned rd, unsigned rn, uint32_t value, Cond cond = kAl) {
        w(cond << 28 | 1u << 25 | op << 21 | uint32_t(s) << 20 | rn << 16 | rd << 12 | (value & 0xFFu));
    }
    void reg(Op op, bool s, unsigned rd, unsigned rn, unsigned rm, unsigned type = 0, unsigned amount = 0, Cond cond = kAl) {
        w(cond << 28 | op << 21 | uint32_t(s) << 20 | rn << 16 | rd << 12 | amount << 7 | type << 5 | rm);
    }
    void reg_by(Op op, bool s, unsigned rd, unsigned rn, unsigned rm, unsigned type, unsigned rs) {
        w(kAl << 28 | op << 21 | uint32_t(s) << 20 | rn << 16 | rd << 12 | rs << 8 | type << 5 | 1u << 4 | rm);
    }
    void branch(const std::string& to, bool link = false, Cond cond = kAl) {
        fixes_.push_back({words_.size(), to});
        w(cond << 28 | (link ? 0x0B000000u : 0x0A000000u));
    }
    void ret() { w(0xE1A0F00Eu); }  // mov pc,lr

    ArmProgram finish(const std::vector<std::string>& vectors) {
        for (const auto& [word, to] : fixes_) {
            const auto it = labels_.find(to);
            if (it == labels_.end()) throw std::logic_error("no label " + to);
            const int32_t d = (static_cast<int32_t>(it->second) - static_cast<int32_t>(word * 4 + 8)) / 4;
            words_[word] |= static_cast<uint32_t>(d) & 0x00FFFFFFu;
        }
        ArmProgram p;
        for (const uint32_t word : words_)
            for (unsigned k = 0; k < 4; ++k) p.bytes.push_back(static_cast<uint8_t>(word >> (8 * k)));
        for (size_t v = 0; v < vectors.size(); ++v) p.at[vectors[v]] = static_cast<uint32_t>(4 * v);
        return p;
    }

private:
    std::vector<uint32_t> words_;
    std::map<std::string, uint32_t> labels_;
    std::vector<std::pair<size_t, std::string>> fixes_;
};

inline ArmProgram arm_program() {
    using A = ArmAsm;
    A a;
    // The eight exception vectors, each a function of the lifter's: the first five branch to a
    // test, the rest return.
    const std::vector<std::string> vectors = {"sum", "shifts", "flags", "memory", "calls"};
    for (const std::string& name : vectors) a.branch(name);
    for (size_t v = vectors.size(); v < 8; ++v) a.ret();

    // sum: r0 = 1 + ... + r0, a loop on the flags of subs.
    a.label("sum");
    a.imm(A::kMov, false, 1, 0, 0);       // mov r1,#0
    a.label("sum_loop");
    a.reg(A::kAdd, false, 1, 1, 0);       // add r1,r1,r0
    a.imm(A::kSub, true, 0, 0, 1);        // subs r0,r0,#1
    a.branch("sum_loop", false, A::kNe);  // bne
    a.reg(A::kMov, false, 0, 0, 1);       // mov r0,r1
    a.ret();

    // shifts: r0 by constants and by r1 (1 to 31), and the shifter's carry into an add.
    a.label("shifts");
    a.reg(A::kMov, false, 2, 0, 0, 0, 3);     // mov r2,r0,lsl #3
    a.reg_by(A::kMov, false, 3, 0, 0, 1, 1);  // mov r3,r0,lsr r1
    a.reg(A::kMov, false, 4, 0, 0, 2, 5);     // mov r4,r0,asr #5
    a.reg(A::kMov, false, 5, 0, 0, 3, 7);     // mov r5,r0,ror #7
    a.reg(A::kMov, true, 6, 0, 0, 0, 1);      // movs r6,r0,lsl #1   (C: r0's top bit)
    a.imm(A::kAdc, false, 7, 1, 0);           // adc r7,r1,#0
    a.reg(A::kMov, false, 8, 0, 0, 3, 0);     // mov r8,r0,rrx
    a.reg_by(A::kMov, false, 9, 0, 0, 0, 1);  // mov r9,r0,lsl r1
    a.ret();

    // flags: r0 against r1, signed and unsigned, by conditional moves; sums and differences
    // with the carry; the logical operations.
    a.label("flags");
    a.reg(A::kCmp, true, 0, 0, 1);                // cmp r0,r1
    a.imm(A::kMov, false, 2, 0, 1, A::kGt);       // movgt r2,#1
    a.imm(A::kMov, false, 2, 0, 2, A::kLe);       // movle r2,#2
    a.imm(A::kMov, false, 3, 0, 1, A::kHi);       // movhi r3,#1
    a.imm(A::kMov, false, 3, 0, 2, A::kLs);       // movls r3,#2
    a.reg(A::kAdd, true, 4, 0, 1);                // adds r4,r0,r1
    a.reg(A::kAdc, false, 5, 0, 1);               // adc r5,r0,r1
    a.reg(A::kSub, true, 6, 0, 1);                // subs r6,r0,r1
    a.imm(A::kSbc, false, 7, 0, 0);               // sbc r7,r0,#0
    a.imm(A::kRsb, false, 8, 0, 100);             // rsb r8,r0,#100
    a.reg(A::kMvn, false, 9, 0, 1);               // mvn r9,r1
    a.imm(A::kBic, false, 10, 0, 0xFF);           // bic r10,r0,#0xFF
    a.reg(A::kEor, false, 11, 0, 1);              // eor r11,r0,r1
    a.imm(A::kTst, true, 0, 0, 1);                // tst r0,#1
    a.imm(A::kMov, false, 12, 0, 7, A::kEq);      // moveq r12,#7
    a.imm(A::kMov, false, 12, 0, 9, A::kNe);      // movne r12,#9
    a.ret();

    // memory: copies r2 words from r0 to r1 with post-indexed loads and stores; then a byte
    // with write-back, a byte store, and a load at a scaled register offset.
    a.label("memory");
    a.label("memory_loop");
    a.w(0xE4903004u);                     // ldr r3,[r0],#4
    a.w(0xE4813004u);                     // str r3,[r1],#4
    a.imm(A::kSub, true, 2, 2, 1);        // subs r2,r2,#1
    a.branch("memory_loop", false, A::kNe);
    a.w(0xE5704001u);                     // ldrb r4,[r0,#-1]!
    a.w(0xE5C14000u);                     // strb r4,[r1]
    a.imm(A::kMov, false, 6, 0, 1);       // mov r6,#1
    a.w(0xE7115106u);                     // ldr r5,[r1,-r6,lsl #2]
    a.ret();

    // calls: r0 = (r0 * r1) * r1 + 2 * r0: registers kept on the stack, a bl, mul and mla, and
    // a return by loading the pc.
    a.label("calls");
    a.w(0xE92D4030u);                     // stmfd sp!,{r4,r5,lr}
    a.reg(A::kMov, false, 4, 0, 0);       // mov r4,r0
    a.reg(A::kMov, false, 5, 0, 1);       // mov r5,r1
    a.branch("calls_sub", true);          // bl
    a.reg(A::kAdd, false, 0, 0, 4);       // add r0,r0,r4
    a.w(0xE8BD8030u);                     // ldmfd sp!,{r4,r5,pc}
    a.label("calls_sub");
    a.w(0xE0020190u);                     // mul r2,r0,r1
    a.w(0xE0230192u);                     // mla r3,r2,r1,r0
    a.reg(A::kMov, false, 0, 0, 3);       // mov r0,r3
    a.ret();
    return a.finish(vectors);
}

}  // namespace qilin::lift_test
