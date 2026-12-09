// Lifted code, run: the programs of lift_programs.hpp as `qilin lift` and `qilin armlift`
// turned them into C++ at build time, compiled by this build's compiler with the game's flags,
// called here, and their results compared with the same sums done in plain C++. No game files:
// CI runs it on every system, so a lifter, helper or compiler fault in what the generated code
// does shows without the disc (the differential test against QEMU, tools/difftest, needs it).
//
// Developer tool: std::print is fine.
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <print>
#include <vector>

#include "arm_functions.hpp"  // generated: the ARM program's functions
#include "arm_guest.hpp"
#include "guest.hpp"
#include "lift_programs.hpp"
#include "memory.hpp"
#include "system.hpp"

using namespace qilin;

namespace {

int failures = 0;
#define CHECK(cond)                                                                     \
    do {                                                                                \
        if (!(cond)) {                                                                  \
            std::println(stderr, "{}:{}: CHECK failed: {}", __FILE__, __LINE__, #cond); \
            ++failures;                                                                 \
        }                                                                               \
    } while (0)

// ---------------------------------------------------------------- SH-4

constexpr uint32_t kIn = 0x8C100000u, kOut = 0x8C101000u, kStack = 0x8C200000u;

uint32_t word(uint32_t a) {
    uint32_t v;
    std::memcpy(&v, rt::g_mem + a, 4);
    return v;
}
void put(uint32_t a, uint32_t v) { std::memcpy(rt::g_mem + a, &v, 4); }
uint32_t bits(float f) { return std::bit_cast<uint32_t>(f); }

// Calls one function of the program with r4-r7 given; the registers as it left them. A stop
// (a function that wasn't lifted, a bad return) is a failure, reported.
rt::Context run(const lift_test::Sh4Program& program, const char* name, uint32_t r4 = 0, uint32_t r5 = 0, uint32_t r6 = 0,
                uint32_t r7 = 0) {
    rt::Context c;
    c.r[4] = r4, c.r[5] = r5, c.r[6] = r6, c.r[7] = r7;
    c.r[8] = 0x88888888u;  // callee-saved: the functions that use it put it back
    c.r[15] = kStack;
    c.fpscr = 0x00040000u;  // DN = 1, single precision, as the game runs
    try {
        rt::call_guest(c, program.at.at(name));
    } catch (const rt::Stop& stop) {
        std::println(stderr, "the lifted SH-4 function '{}' stopped:", name);
        rt::report(stderr, stop, &c);
        ++failures;
    }
    CHECK(c.r[15] == kStack && c.r[8] == 0x88888888u && c.fpscr == 0x00040000u);
    return c;
}

void test_sh4() {
    const lift_test::Sh4Program program = lift_test::sh4_program();
    rt::GuestMemory memory;
    if (!memory.ok()) {
        std::println(stderr, "cannot map the guest's memory: {}", memory.error());
        ++failures;
        return;
    }
    rt::g_mem = memory.base();
    std::memcpy(rt::g_mem + lift_test::Sh4Program::kBase, program.bytes.data(), program.bytes.size());

    CHECK(run(program, "sum", 1).r[0] == 1);
    CHECK(run(program, "sum", 100).r[0] == 5050);
    CHECK(run(program, "sum", 65535).r[0] == 65535u * 65536u / 2u);

    for (const auto& [x, y] : {std::pair<uint32_t, uint32_t>{7, 6}, {0xFFFFFFFBu, 1000}, {0x12345678u, 0x9ABCDEF0u}, {0x80000000u, 0x80000000u}}) {
        const rt::Context c = run(program, "multiply", x, y);
        const int64_t s = int64_t(int32_t(x)) * int64_t(int32_t(y));
        const uint64_t u = uint64_t(x) * uint64_t(y);
        CHECK(c.r[0] == uint32_t(uint64_t(s) >> 32) && c.r[1] == uint32_t(s) && c.r[2] == uint32_t(u) && c.r[3] == uint32_t(u >> 32));
    }

    for (const auto& [n, d] : {std::pair<uint32_t, uint32_t>{1000000, 1000}, {0x12345678u, 0x4321u}, {65535, 1}, {0, 7}, {99, 100}})
        CHECK(run(program, "divide", n, d).r[0] == n / d);

    for (const auto& [v, n] : {std::pair<uint32_t, int32_t>{0x80001234u, 4}, {0x80001234u, -4}, {0x80001234u, -32}, {0x7FFFFF81u, 31},
                               {0x7FFFFF81u, -31}, {0x000000FFu, 0}}) {
        const rt::Context c = run(program, "shifts", v, uint32_t(n));
        const unsigned left = unsigned(n) & 31u, right = (~unsigned(n) & 31u) + 1u;
        const uint32_t arithmetic = n >= 0 ? v << left : right == 32 ? uint32_t(int32_t(v) >> 31) : uint32_t(int32_t(v) >> right);
        const uint32_t logical = n >= 0 ? v << left : right == 32 ? 0u : v >> right;
        CHECK(c.r[0] == arithmetic && c.r[1] == logical);
        CHECK(c.r[2] == (v << 1 | 1u) && c.r[3] == v >> 31);
        CHECK(c.r[6] == (v >> 16 | v << 16) + uint32_t(int32_t(int8_t(v))));
    }

    {
        const uint32_t source[5] = {0x11223344u, 0x55667788u, 0x99AABBCCu, 0xDDEEFF00u, 0x8001FE85u};
        for (unsigned i = 0; i < 5; ++i) put(kIn + 4 * i, source[i]);
        for (unsigned i = 0; i < 8; ++i) put(kOut + 4 * i, 0xCCCCCCCCu);
        const rt::Context c = run(program, "memory", kIn, kOut, 5);
        CHECK(c.r[4] == kIn + 20 && c.r[5] == kOut + 16);
        for (unsigned i = 0; i < 4; ++i) CHECK(word(kOut + 4 * i) == source[i]);
        CHECK(word(kOut + 16) == 0xFFFFFF85u);  // the last one's first byte, sign-extended, written over it
        CHECK(word(kOut + 20) == 0xCCCCCCCCu);
        CHECK(word(kOut + 24) == 0xFFFFFE85u);  // and its first word
        CHECK(word(kOut + 28) == 0xCCCCCCCCu);
    }

    CHECK(run(program, "calls", 5, 7).r[0] == 36);
    CHECK(run(program, "calls", 0xFFFFFFFFu, 2).r[0] == 3);
    CHECK(run(program, "slots", 0).r[0] == 27);
    CHECK(run(program, "slots", 5).r[0] == 37);
    CHECK(run(program, "slots", 0xFFFFFFF0u).r[0] == 17);

    for (const auto& [x, y] : {std::pair<uint64_t, uint64_t>{0x00000001FFFFFFFFull, 0x0000000000000001ull},
                               {0xFFFFFFFFFFFFFFFFull, 0x0000000000000002ull}, {0x8000000012345678ull, 0x7FFFFFFF00000001ull}}) {
        const rt::Context c = run(program, "carry", uint32_t(x >> 32), uint32_t(x), uint32_t(y >> 32), uint32_t(y));
        const uint64_t sum = x + y;
        const uint32_t high = uint32_t(sum >> 32), low = uint32_t(sum);
        CHECK(c.r[0] == high && c.r[1] == low && c.r[2] == (sum < x ? 1u : 0u));
        CHECK(c.r[3] == (high >= low ? 1u : 0u) && c.r[6] == (int32_t(high) > int32_t(low) ? 1u : 0u) && c.r[7] == 0u - low);
    }

    {
        const float a = 1.5f, b = 2.25f, d = -3.0f, e = 10.0f;  // (the program's a, b, c, d: c is e here)
        put(kIn, bits(a)), put(kIn + 4, bits(b)), put(kIn + 8, bits(e)), put(kIn + 12, bits(d));
        const rt::Context c = run(program, "floats", kIn, kOut);
        CHECK(word(kOut) == bits(b + a));
        CHECK(word(kOut + 4) == bits(e * d));
        CHECK(word(kOut + 8) == bits(e / b));
        CHECK(word(kOut + 12) == bits(std::fma(a, b, d)));
        CHECK(word(kOut + 16) == bits(std::sqrt(e)));
        CHECK(c.r[0] == uint32_t(-30));
        CHECK(word(kOut + 20) == bits(30.0f));
        CHECK(c.r[1] == 1);
    }

    {
        // The matrix, column-major (element (row, column) at 4 * column + row), and a vector.
        float m[16], v[4] = {1.0f, 2.0f, 3.0f, 4.0f};
        for (unsigned i = 0; i < 16; ++i) m[i] = float(int(i * 7 % 11) - 5) * 0.5f;
        for (unsigned i = 0; i < 16; ++i) put(kIn + 4 * i, bits(m[i]));
        for (unsigned i = 0; i < 4; ++i) put(kIn + 64 + 4 * i, bits(v[i]));
        run(program, "vectors", kIn, kOut, 0x2000);  // an eighth of a turn
        double inner = 0;
        for (unsigned i = 0; i < 4; ++i) inner += double(v[i]) * double(v[i]);
        CHECK(word(kOut) == bits(float(inner)));
        for (unsigned row = 0; row < 4; ++row) {
            double sum = 0;
            for (unsigned column = 0; column < 4; ++column) sum += double(m[4 * column + row]) * double(v[column]);
            CHECK(word(kOut + 4 + 4 * row) == bits(float(sum)));
        }
        CHECK(word(kOut + 20) == 0x3F3504F3u && word(kOut + 24) == 0x3F3504F3u);  // sin and cos of 45 degrees
        CHECK(word(kOut + 28) == bits(1.0f / std::sqrt(float(inner))));
    }

    {
        const float x = 1.1f;
        put(kIn, bits(x));
        run(program, "doubles", kIn, kOut);
        CHECK(word(kOut) == bits(float(double(x) * double(x) + double(x))));
    }
    rt::g_mem = nullptr;
}

// ---------------------------------------------------------------- ARM

constexpr uint32_t kArmIn = 0x10000u, kArmOut = 0x10100u, kArmStack = 0x18000u, kArmReturn = 0x00123454u;

uint32_t arm_word(uint32_t a) {
    uint32_t v;
    std::memcpy(&v, arm_rt::g_ram + a, 4);
    return v;
}

// Calls the function a vector leads to, with r0-r2 given; the registers as it left them.
arm_rt::Context arm_run(const lift_test::ArmProgram& program, const char* name, uint32_t r0 = 0, uint32_t r1 = 0, uint32_t r2 = 0) {
    arm_rt::Context c;
    c.r[0] = r0, c.r[1] = r1, c.r[2] = r2;
    c.r[13] = kArmStack, c.r[14] = kArmReturn;
    const arm_rt::Fn fn = arm_rt::find(program.at.at(name));
    CHECK(fn != nullptr);
    if (!fn) return c;
    try {
        fn(c);
    } catch (const arm_rt::Stop& stop) {
        std::println(stderr, "the lifted ARM function '{}' stopped: kind {} at {:06x} (value {:08x})", name, uint32_t(stop.kind), stop.pc,
                     stop.value);
        ++failures;
    }
    CHECK(c.ret == kArmReturn && c.r[13] == kArmStack);
    return c;
}

void test_arm() {
    const lift_test::ArmProgram program = lift_test::arm_program();
    std::vector<uint8_t> ram(2u << 20);
    std::memcpy(ram.data(), program.bytes.data(), program.bytes.size());
    arm_rt::g_ram = ram.data();
    CHECK(arm_rt::g_function_count >= 8);
    // The vectors by name too, as the port calls the driver's reset and FIQ vectors.
    {
        arm_rt::Context c;
        c.r[0] = 4, c.r[14] = kArmReturn;
        armgen::arm_000000(c);
        CHECK(c.r[0] == 10 && c.ret == kArmReturn);
        arm_rt::Context idle;
        idle.r[14] = kArmReturn;
        armgen::arm_00001c(idle);
        CHECK(idle.ret == kArmReturn);
    }

    CHECK(arm_run(program, "sum", 1).r[0] == 1);
    CHECK(arm_run(program, "sum", 1000).r[0] == 500500);

    for (const auto& [v, n] : {std::pair<uint32_t, uint32_t>{0x80001234u, 4}, {0x7FFFFFFFu, 31}, {0xF00000F1u, 1}, {0x00000001u, 17}}) {
        const arm_rt::Context c = arm_run(program, "shifts", v, n);
        const uint32_t carry = v >> 31;
        CHECK(c.r[2] == v << 3 && c.r[3] == v >> n && c.r[4] == uint32_t(int32_t(v) >> 5) && c.r[5] == (v >> 7 | v << 25));
        CHECK(c.r[6] == v << 1 && c.r[7] == n + carry && c.r[8] == (carry << 31 | v >> 1) && c.r[9] == v << n);
    }

    for (const auto& [x, y] : {std::pair<uint32_t, uint32_t>{5, 7}, {7, 5}, {0xFFFFFFFEu, 3}, {3, 0xFFFFFFFEu}, {0x80000000u, 0x80000000u},
                               {0x12345601u, 0x12345601u}}) {
        const arm_rt::Context c = arm_run(program, "flags", x, y);
        CHECK(c.r[2] == (int32_t(x) > int32_t(y) ? 1u : 2u) && c.r[3] == (x > y ? 1u : 2u));
        const uint32_t carry = uint32_t((uint64_t(x) + y) >> 32), no_borrow = x >= y ? 1u : 0u;
        CHECK(c.r[4] == x + y && c.r[5] == x + y + carry && c.r[6] == x - y && c.r[7] == x - (1u - no_borrow));
        CHECK(c.r[8] == 100u - x && c.r[9] == ~y && c.r[10] == (x & ~0xFFu) && c.r[11] == (x ^ y) && c.r[12] == (x & 1u ? 9u : 7u));
    }

    {
        const uint32_t source[4] = {0x11223344u, 0x55667788u, 0x99AABBCCu, 0xA5EEFF00u};
        std::memcpy(ram.data() + kArmIn, source, sizeof source);
        std::memset(ram.data() + kArmOut, 0xCC, 32);
        const arm_rt::Context c = arm_run(program, "memory", kArmIn, kArmOut, 4);
        CHECK(c.r[0] == kArmIn + 15 && c.r[1] == kArmOut + 16 && c.r[2] == 0);
        for (unsigned i = 0; i < 4; ++i) CHECK(arm_word(kArmOut + 4 * i) == source[i]);
        CHECK(c.r[4] == 0xA5u && arm_word(kArmOut + 16) == 0xCCCCCCA5u && c.r[5] == source[3]);
    }

    for (const auto& [x, y] : {std::pair<uint32_t, uint32_t>{3, 4}, {0xFFFFFFFFu, 2}, {0x10001u, 0x10001u}}) {
        arm_rt::Context c = arm_run(program, "calls", x, y);
        CHECK(c.r[0] == x * y * y + 2u * x);
    }
    // The shifter by a register's low byte at and past 32, and by an immediate's 0 (LSR and ASR #32),
    // with the carries the ARM gives them; a low byte of 0 leaves the value and the carry alone.
    bool carry = false;
    CHECK(arm_rt::shift_reg(0x80000001u, arm_rt::kLsl, 32, false, carry) == 0 && carry);
    CHECK(arm_rt::shift_reg(0x80000001u, arm_rt::kLsl, 33, true, carry) == 0 && !carry);
    CHECK(arm_rt::shift_reg(0x80000001u, arm_rt::kLsr, 32, false, carry) == 0 && carry);
    CHECK(arm_rt::shift_reg(0x80000001u, arm_rt::kLsr, 33, true, carry) == 0 && !carry);
    CHECK(arm_rt::shift_reg(0x80000000u, arm_rt::kAsr, 40, false, carry) == 0xFFFFFFFFu && carry);
    CHECK(arm_rt::shift_reg(0x80000001u, arm_rt::kRor, 32, false, carry) == 0x80000001u && carry);
    CHECK(arm_rt::shift_reg(0x12345678u, arm_rt::kLsl, 0x100, true, carry) == 0x12345678u && carry);
    CHECK(arm_rt::shift_imm(0x80000000u, arm_rt::kLsr, 0, false, carry) == 0 && carry);
    CHECK(arm_rt::shift_imm(0x7FFFFFFFu, arm_rt::kAsr, 0, true, carry) == 0 && !carry);
    // A word load from an unaligned address: the aligned word, rotated.
    arm_rt::st(0x100, 0x44332211u, 4);
    CHECK(arm_rt::ldr(0x101) == 0x11443322u && arm_rt::ldr(0x103) == 0x33221144u);
    // Mode changes keep each mode's banked registers: r13-r14 for IRQ and SVC, r8-r14 for FIQ.
    {
        arm_rt::Context m;  // SVC, as at reset
        m.r[8] = 8, m.r[13] = 0x1000;
        arm_rt::set_cpsr(m, arm_rt::kIrq | 0xC0u, 1, 0);
        m.r[13] = 0x2000;
        arm_rt::set_cpsr(m, arm_rt::kFiq | 0xC0u, 1, 0);
        CHECK(m.r[8] == 0 && m.r[13] == 0);
        m.r[8] = 0x88;
        arm_rt::set_cpsr(m, arm_rt::kSvc | 0xC0u, 1, 0);
        CHECK(m.r[8] == 8 && m.r[13] == 0x1000);
        arm_rt::set_cpsr(m, arm_rt::kIrq | 0xC0u, 1, 0);
        CHECK(m.r[8] == 8 && m.r[13] == 0x2000);
        arm_rt::set_cpsr(m, arm_rt::kFiq | 0xC0u, 1, 0);
        CHECK(m.r[8] == 0x88 && (arm_rt::cpsr(m) & 0x1Fu) == arm_rt::kFiq);
        // User mode can write the flags, not the mode; and has no SPSR to return with.
        arm_rt::set_cpsr(m, arm_rt::kUsr, 1, 0);
        arm_rt::set_cpsr(m, 0x80000000u | arm_rt::kSvc, 9, 0);
        CHECK((m.control & 0x1Fu) == arm_rt::kUsr && m.n);
        bool stopped = false;
        try {
            arm_rt::restore_cpsr(m, 0x40);
        } catch (const arm_rt::Stop& s) {
            stopped = s.kind == arm_rt::Stop::Unsupported && s.pc == 0x40;
        }
        CHECK(stopped);
    }
    arm_rt::st(arm_rt::kRamMask, 0x5678, 2);
    CHECK(ram.back() == 0x78 && ram.front() == 0x56);
    CHECK(arm_rt::ld(arm_rt::kRamMask, 2) == 0x5678);
    arm_rt::g_reg_read = [](uint32_t, unsigned) -> uint32_t { return 1; };
    bool rejected = false;
    try {
        (void)arm_rt::ld(UINT32_MAX, 2);
    } catch (const arm_rt::Stop& fault) {
        rejected = fault.kind == arm_rt::Stop::Memory;
    }
    CHECK(rejected);
    arm_rt::g_reg_read = nullptr;
    arm_rt::g_ram = nullptr;
}

}  // namespace

int main() {
    test_sh4();
    test_arm();
    if (failures) {
        std::println("{} lifted-code check(s) failed", failures);
        return 1;
    }
    std::println("lifted SH-4 and ARM code: all checks passed");
    return 0;
}
