#include <array>
// Self-contained tests: SHA-256, the SH-4 decoder, IP.BIN and boot-file
// parsing, function discovery on synthetic programs, and the GD-ROM reader on a synthetic disc image written to a
// temporary folder. No game files required (runs in CI).
#include <algorithm>
#include <ranges>
#include <bit>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <map>
#include <print>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <span>
#include <vector>

#include "bios.hpp"
#include "bootfile.hpp"
#include "cfg.hpp"
#include "arm/decoder.hpp"
#include "arm/lifter.hpp"
#include "decoder.hpp"
#include "drive.hpp"
#include "romfont.hpp"
#include "onchip.hpp"
#include "rtc.hpp"
#include "bus.hpp"
#include "transfer.hpp"
#include "system.hpp"
#include "gdrom.hpp"
#include "identify.hpp"
#include "guest.hpp"
#include "fiber.hpp"
#include "memory.hpp"
#include "path.hpp"
#include "lifter.hpp"
#include "report.hpp"
#include "sha256.hpp"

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

// ---------------------------------------------------------------- SHA-256

std::vector<uint8_t> pattern(size_t n) {
    std::vector<uint8_t> v(n);
    for (size_t i = 0; i < n; ++i) v[i] = static_cast<uint8_t>(i * 7 + 3);
    return v;
}

void test_sha256() {
    CHECK(sha256_hex({}) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    const std::string_view abc = "abc";
    CHECK(sha256_hex({reinterpret_cast<const uint8_t*>(abc.data()), abc.size()}) ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    // Padding edges: the length fits in the last block, just doesn't, and exact blocks.
    CHECK(sha256_hex(pattern(55)) == "e7313d333c272e639f790978283f9eb392e843d0f29b7016828bb1daa4aac70b");
    CHECK(sha256_hex(pattern(56)) == "4324d65f3c103567f5589c710bc08f8523f929a9272e3af36fc968e52abc6c27");
    CHECK(sha256_hex(pattern(63)) == "81c80242132f230c3bd41b3e63bbcff16107339549214a99614ff26664625055");
    CHECK(sha256_hex(pattern(64)) == "39e3d7b6b5d075d37d053ad89b24b41bef4f3c29760c84447cab3f3be1882241");
    CHECK(sha256_hex(pattern(119)) == "9ce7368e4daf32341631b492e80359dc9f594b48453cd0dd5bf0b19279cc177e");
    CHECK(sha256_hex(pattern(1000)) == "1e9bc38cbf860b9ec31918b065f9b52476c549a782e0e7990bed8ce3868d2371");
    const std::vector<uint8_t> million(1000000, 'a');
    CHECK(sha256_hex(million) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

// ---------------------------------------------------------------- decoder

std::string dis(uint16_t word, uint32_t pc = 0x8C010000u) { return sh4::disasm(sh4::decode(word), pc); }

void test_decoder() {
    using sh4::Op;
    // Text, as GNU objdump prints it (tools/check/verify_decoder.py compares all 65,536 words).
    CHECK(dis(0x0009) == "nop");
    CHECK(dis(0x000B) == "rts");
    CHECK(dis(0x4F22) == "sts.l pr,@-r15");
    CHECK(dis(0x2FE6) == "mov.l r14,@-r15");
    CHECK(dis(0x7FFC) == "add #-4,r15");
    CHECK(dis(0xE17F) == "mov #127,r1");
    CHECK(dis(0xE180) == "mov #-128,r1");
    CHECK(dis(0x80AA) == "mov.b r0,@(10,r10)");
    CHECK(dis(0x81AA) == "mov.w r0,@(20,r10)");
    CHECK(dis(0x1AAA) == "mov.l r10,@(40,r10)");
    CHECK(dis(0x5AB3) == "mov.l @(12,r11),r10");
    CHECK(dis(0xC2AA) == "mov.l r0,@(680,gbr)");
    CHECK(dis(0xCDAA) == "and.b #170,@(r0,gbr)");
    CHECK(dis(0x0AC2) == "stc r4_bank,r10");
    CHECK(dis(0x000F) == "mac.l @r0+,@r0+");
    CHECK(dis(0x4A5F) == "mac.w @r5+,@r10+");
    CHECK(dis(0xF2FD) == "fsca fpul,dr2");
    CHECK(dis(0xFA7D) == "fsrra fr10");
    CHECK(dis(0xF6ED) == "fipr fv8,fv4");
    CHECK(dis(0xF9FD) == "ftrv xmtrx,fv8");
    CHECK(dis(0xF12E) == "fmac fr0,fr2,fr1");
    CHECK(dis(0xF3FD) == "fschg");
    CHECK(dis(0xFBFD) == "frchg");
    CHECK(dis(0x8D00) == "bt.s 0x8c010004");

    // PC-relative: mov.w from pc + 4, mov.l and mova from the longword at or before pc + 4.
    CHECK(dis(0x9102, 0x8C010000u) == "mov.w 0x8c010008,r1");
    CHECK(dis(0x9102, 0x8C010002u) == "mov.w 0x8c01000a,r1");
    CHECK(dis(0xD101, 0x8C010000u) == "mov.l 0x8c010008,r1");
    CHECK(dis(0xD101, 0x8C010002u) == "mov.l 0x8c010008,r1");
    CHECK(dis(0xC701, 0x8C010002u) == "mova 0x8c010008,r0");
    // Branches: pc + 4 + signed displacement * 2.
    CHECK(dis(0xA003, 0x8C010000u) == "bra 0x8c01000a");
    CHECK(dis(0xAFFF, 0x8C010000u) == "bra 0x8c010002");
    CHECK(dis(0xB800, 0x8C010000u) == "bsr 0x8c00f004");
    CHECK(dis(0x8BFE, 0x8C010000u) == "bf 0x8c010000");
    CHECK(sh4::decode(0xA7FF).branch_target(0x8C010000u) == 0x8C011002u);

    // Not instructions on the SH7091.
    // (0x4036 and 0x403A are the SH-4A's `ldc.l @rN+,sgr` and `ldc rN,sgr`.)
    for (const unsigned w : {0x0000u, 0x0001u, 0xFFFDu, 0xF7FDu, 0xF1ADu, 0xF1BDu, 0x4036u, 0x403Au,
                             0xF0CDu, 0x8200u, 0x8600u, 0x8A00u, 0x8E00u, 0xFFFFu}) {
        CHECK(!sh4::decode(static_cast<uint16_t>(w)).valid());
        CHECK(dis(static_cast<uint16_t>(w)) == std::format(".word 0x{:04x}", w));
    }

    // Properties the analysis will lean on.
    const auto flags = [](uint16_t w) { return sh4::spec(sh4::decode(w).op).flags; };
    CHECK(sh4::decode(0x400B).op == Op::jsr);
    CHECK((flags(0x400B) & (sh4::kBranch | sh4::kDelayed | sh4::kCall | sh4::kIndirect)) ==
          (sh4::kBranch | sh4::kDelayed | sh4::kCall | sh4::kIndirect));
    CHECK((flags(0x8900) & sh4::kConditional) && !(flags(0x8900) & sh4::kDelayed));  // bt
    CHECK((flags(0x8D00) & sh4::kConditional) && (flags(0x8D00) & sh4::kDelayed));   // bt.s
    CHECK((flags(0x000B) & sh4::kReturn) && (flags(0x000B) & sh4::kDelayed));
    CHECK((flags(0xD000) & sh4::kPcRelative) && (flags(0xD000) & sh4::kSlotIllegal));
    CHECK(flags(0xF00C) & sh4::kFpSize);       // fmov
    CHECK(flags(0xF000) & sh4::kFpPrecision);  // fadd
    CHECK(flags(0x400E) & sh4::kPrivileged);   // ldc rN,sr
    CHECK(!(flags(0x401E) & sh4::kPrivileged));  // ldc rN,gbr

    // Every form decodes back to itself, and every valid word belongs to
    // exactly the form the table gives it.
    size_t valid = 0;
    for (uint32_t w = 0; w < 65536; ++w) {
        const sh4::Insn in = sh4::decode(static_cast<uint16_t>(w));
        if (!in.valid()) continue;
        ++valid;
        const sh4::Spec& s = sh4::spec(in.op);
        CHECK((w & s.mask) == s.match);
    }
    CHECK(sh4::specs().size() == static_cast<size_t>(Op::count_) - 1);
    for (const sh4::Spec& s : sh4::specs()) CHECK(sh4::decode(s.match).op == s.op);
    // The count the binutils cross-check agreed on (docs/recompiler-core.md).
    CHECK(valid == sh4::kValidWords);
}

// ---------------------------------------------------------------- IP.BIN and the boot file

void put_field(std::vector<uint8_t>& d, size_t offset, size_t size, std::string_view text) {
    std::memset(d.data() + offset, ' ', size);
    std::memcpy(d.data() + offset, text.data(), std::min(size, text.size()));
}

std::vector<uint8_t> synthetic_ip_bin() {
    std::vector<uint8_t> ip(kIpBinSize, 0);
    put_field(ip, 0x00, 16, "SEGA SEGAKATANA");
    put_field(ip, 0x10, 16, "SEGA ENTERPRISES");
    put_field(ip, 0x20, 16, "ABCD GD-ROM1/1");
    put_field(ip, 0x30, 8, "JUE");
    put_field(ip, 0x38, 8, "0799A10");
    put_field(ip, 0x40, 10, "T-00000");
    put_field(ip, 0x4A, 6, "V1.002");
    put_field(ip, 0x50, 16, "20001130");
    put_field(ip, 0x60, 16, "1ST_READ.BIN");
    put_field(ip, 0x70, 16, "QILIN TESTS");
    put_field(ip, 0x80, 128, "A SYNTHETIC DISC");
    return ip;
}

void test_ip_bin() {
    std::vector<uint8_t> bytes = synthetic_ip_bin();
    const auto ip = IpBin::parse(bytes);
    CHECK(ip.has_value());
    if (ip) {
        CHECK(ip->hardware_id == "SEGA SEGAKATANA");
        CHECK(ip->device_info == "ABCD GD-ROM1/1");
        CHECK(ip->area_symbols == "JUE");
        CHECK(ip->product_number == "T-00000");
        CHECK(ip->version == "V1.002");
        CHECK(ip->release_date == "20001130");
        CHECK(ip->boot_file == "1ST_READ.BIN");
        CHECK(ip->title == "A SYNTHETIC DISC");
        CHECK(!ip->uses_windows_ce);
        CHECK(ip->supports_vga);
    }
    put_field(bytes, 0x38, 8, "0799A01");
    const auto ce = IpBin::parse(bytes);
    CHECK(ce && ce->uses_windows_ce && !ce->supports_vga);

    // The first 256 bytes are enough; fewer, another console's ID, bytes
    // that aren't text, a bad peripherals field or no boot file are refused.
    CHECK(IpBin::parse(std::span(bytes).first(0x100)).has_value());
    CHECK(!IpBin::parse(std::span(bytes).first(0xFF)));
    auto bad = synthetic_ip_bin();
    put_field(bad, 0x00, 16, "SEGA SEGASATURN");
    CHECK(!IpBin::parse(bad));
    bad = synthetic_ip_bin();
    bad[0x85] = 0;
    CHECK(!IpBin::parse(bad));
    bad = synthetic_ip_bin();
    put_field(bad, 0x38, 8, "07Z9A10");
    CHECK(!IpBin::parse(bad));
    bad = synthetic_ip_bin();
    put_field(bad, 0x60, 16, "");
    CHECK(!IpBin::parse(bad));
}

void test_boot_file() {
    // mov.l 0x8c010004,r1 ; rts ; a literal ; nop
    const std::vector<uint8_t> bytes = {0x00, 0xD1, 0x0B, 0x00, 0x78, 0x56, 0x34, 0x12, 0x09, 0x00};
    const auto boot = BootFile::parse(bytes);
    CHECK(boot.has_value());
    if (boot) {
        CHECK(boot->base() == 0x8C010000u && boot->entry() == 0x8C010000u && boot->end() == 0x8C01000Au);
        CHECK(boot->sha256 == sha256_hex(bytes));
        CHECK(boot->u16(0x8C010000u) == 0xD100);
        CHECK(boot->u32(0x8C010004u) == 0x12345678u);
        CHECK(boot->u8(0x8C010009u) == 0x00);
        CHECK(boot->mapped(0x8C010009u) && !boot->mapped(0x8C01000Au) && !boot->mapped(0x8C00FFFFu));
        CHECK(!boot->mapped(0x8C010008u, 4));
        bool threw = false;
        try {
            (void)boot->u32(0x8C010008u);
        } catch (const BootFileError& e) {
            threw = std::string_view(e.what()).ends_with(" at 0x8C010008");  // the message names the address
        }
        CHECK(threw);
        CHECK(known_build(boot->sha256) == nullptr);
        // The game's own table (<game>/recomp/known_builds.cpp): each build found by its SHA-256,
        // and each supported disc's program one of them.
        CHECK(!known_builds().empty());
        for (const KnownBuild& build : known_builds())
            CHECK(build.sha256.size() == 64 && known_build(build.sha256) == &build && !build.file.empty());
        for (const SupportedDisc& disc : supported_discs()) {
            const KnownBuild* program = known_build(disc.sha256);
            CHECK(program && program->file == disc.program && program->product_number == disc.product && program->version == disc.version);
        }
        const std::string json = to_json(*boot, nullptr);
        CHECK(json.contains("\"build\": null"));
        CHECK(json.contains("\"load_address\": \"0x8C010000\""));
    }
    CHECK(!BootFile::parse({}));
    const std::vector<uint8_t> too_big((16u << 20) - 0x10000 + 2);
    CHECK(!BootFile::parse(too_big));
    CHECK(BootFile::parse(std::span(too_big).first(too_big.size() - 2)).has_value());
    CHECK(json_string("a\"b\\c\n") == "\"a\\\"b\\\\c\\u000a\"");
}

// ---------------------------------------------------------------- function discovery

BootFile program_of(std::span<const uint16_t> words) {
    std::vector<uint8_t> bytes;
    for (const unsigned w : words) {
        bytes.push_back(static_cast<uint8_t>(w));
        bytes.push_back(static_cast<uint8_t>(w >> 8));
    }
    return *BootFile::parse(bytes);
}
BootFile program(std::initializer_list<unsigned> words) {
    std::vector<uint16_t> halves;
    for (const unsigned w : words) halves.push_back(static_cast<uint16_t>(w));
    return program_of(halves);
}

// setjmp by its shape (find_setjmp), in a program that isn't a known build (another region's).
void test_find_setjmp() {
    const std::vector<uint16_t> setjmp{
        0x24F2, 0x14E1, 0x0E2A, 0x14E2, 0x5E41,                  // r15 at @r4, r14, pr by way of r14
        0x14D3, 0x14C4, 0x14B5, 0x14A6, 0x1497, 0x1488, 0x1479,  // r13 to r7
        0x006A, 0x1402, 0xF4FA, 0xF4EB, 0x000B, 0xE000};         // FPSCR, two floats; rts; mov #0,r0
    const auto bytes = [](const std::vector<uint16_t>& code) {
        std::vector<uint8_t> out;
        for (const uint16_t w : code) out.push_back(static_cast<uint8_t>(w)), out.push_back(static_cast<uint8_t>(w >> 8));
        return out;
    };
    // bsr to setjmp, at the program's start + 0x14; rts; and a function that stores r15 and r14 only.
    std::vector<uint16_t> program{0xB008, 0x0009, 0x000B, 0x0009, 0x24F2, 0x14E1, 0x000B, 0xE000, 0x0009, 0x0009};
    program.insert(program.end(), setjmp.begin(), setjmp.end());
    CHECK(find_setjmp(bytes(program), kBootFileAddress) == kBootFileAddress + 0x14);
    auto boot = BootFile::parse(bytes(program));
    CHECK(boot.has_value());
    if (boot) {
        Cfg cfg(*boot);
        cfg.run();
        CHECK(cfg.setjmp() == kBootFileAddress + 0x14 && cfg.functions().contains(cfg.setjmp()));
    }
    // One that keeps a register less, or returns something else, isn't it; of two, neither is taken.
    struct Edit {
        size_t at;
        uint16_t word;
    };
    for (const Edit& edit : {Edit{9, 0x0009}, Edit{17, 0xE001}, Edit{3, 0x0009}}) {
        std::vector<uint16_t> other = program;
        other[10 + edit.at] = edit.word;
        CHECK(find_setjmp(bytes(other), kBootFileAddress) == 0);
    }
    program.insert(program.end(), setjmp.begin(), setjmp.end());
    CHECK(find_setjmp(bytes(program), kBootFileAddress) == 0);
    CHECK(find_setjmp({}, kBootFileAddress) == 0);
}

void test_cfg() {
    constexpr uint32_t B = 0x8C010000u;
    // Five functions, each found a different way.
    const BootFile boot = program({
        /* 00 main */ 0xD102,  // mov.l 0x0c,r1      (the address of A)
        /* 02 */ 0x410B,       // jsr @r1
        /* 04 */ 0x0009,       // nop
        /* 06 */ 0x000B,       // rts
        /* 08 */ 0x0009,       // nop
        /* 0a */ 0x0000,       // padding
        /* 0c */ 0x0010, 0x0C01,  // P0 alias of A
        /* 10 A */ 0x6043,     // mov r4,r0
        /* 12 */ 0xE103,       // mov #3,r1
        /* 14 */ 0x3012,       // cmp/hs r1,r0
        /* 16 */ 0x890B,       // bt 0x30            (default)
        /* 18 */ 0x4000,       // shll r0
        /* 1a */ 0x6103,       // mov r0,r1
        /* 1c */ 0xC701,       // mova 0x24,r0
        /* 1e */ 0x001D,       // mov.w @(r0,r1),r0
        /* 20 */ 0x0023,       // braf r0
        /* 22 */ 0x0009,       // nop
        /* 24 */ 0x0006, 0x0008, 0x000C,  // table: 0x2a, 0x2c, 0x30
        /* 2a */ 0xE001,       // mov #1,r0
        /* 2c */ 0x000B,       // rts
        /* 2e */ 0x0009,       // nop
        /* 30 */ 0xD301,       // mov.l 0x38,r3      (the address of C)
        /* 32 */ 0x432B,       // jmp @r3            (a tail call)
        /* 34 */ 0x0009,       // nop
        /* 36 */ 0x0000,       // padding
        /* 38 */ 0x0040, 0x0C01,  // P0 alias of C
        /* 3c */ 0x0000, 0x0000,
        /* 40 C */ 0xD201,     // mov.l 0x48,r2      (the address of D: a callback, never called here)
        /* 42 */ 0x000B,       // rts
        /* 44 */ 0x0009,       // nop
        /* 46 */ 0x0000,
        /* 48 */ 0x0050, 0x0C01,  // P0 alias of D
        /* 4c */ 0x0000, 0x0000,
        /* 50 D */ 0x000B,     // rts
        /* 52 */ 0x0009,       // nop
        /* 54 E */ 0xE000,     // mov #0,r0          (nothing refers to E: found as the gap after D)
        /* 56 */ 0x000B,       // rts
        /* 58 */ 0x0009,       // nop
        /* 5a */ 0xFFFF, 0xFFFF,  // data
    });
    Cfg cfg(boot);
    cfg.run();
    const auto& fns = cfg.functions();
    CHECK(fns.size() == 5);
    {
        // Switches whose bound isn't beside the compare: the table ends at its first label (18
        // Wheeler's 0x8C0DAB00 and 0x8C076A40).
        const BootFile early = program({
            /* 00 */ 0xE102,          // mov #2,r1        (the bound, a block earlier)
            /* 02 */ 0x2448,          // tst r4,r4
            /* 04 */ 0x890C,          // bt 0x20
            /* 06 */ 0x0009, 0x0009, 0x0009, 0x0009, 0x0009,
            /* 10 */ 0x3516,          // cmp/hi r1,r5
            /* 12 */ 0x8905,          // bt 0x20
            /* 14 */ 0xC701,          // mova 0x1c,r0
            /* 16 */ 0x015C,          // mov.b @(r0,r5),r1
            /* 18 */ 0x611C,          // extu.b r1,r1
            /* 1a */ 0x0123,          // braf r1
            /* 1c */ 0x0009,          // (the slot)
            /* 1e */ 0x0009,
            /* 20 */ 0x000B, 0x0009,  // rts ; nop
        });
        Cfg none(early);              // its table (at 0x1c) isn't one: the braf stays unresolved
        none.run();
        CHECK(none.functions().at(B).jtabs.empty() && none.functions().at(B).itails.size() == 1);
        CHECK(none.blind_switches().size() == 1);
        const BootFile spoken = program({
            /* 00 */ 0xE102,          // mov #2,r1
            /* 02 */ 0x2448,          // tst r4,r4
            /* 04 */ 0x890D,          // bt 0x22
            /* 06 */ 0x0009, 0x0009, 0x0009, 0x0009, 0x0009,
            /* 10 */ 0x3516,          // cmp/hi r1,r5
            /* 12 */ 0x8906,          // bt 0x22
            /* 14 */ 0xC702,          // mova 0x20,r0
            /* 16 */ 0x0009,
            /* 18 */ 0x015C,          // mov.b @(r0,r5),r1
            /* 1a */ 0x611C,          // extu.b r1,r1
            /* 1c */ 0x0123,          // braf r1
            /* 1e */ 0x0009,
            /* 20 */ 0x0408, 0x0002,  // 0x28, 0x24, 0x22 (inside the table: not one)
            /* 24 */ 0xE001, 0x0009,  // mov #1,r0
            /* 28 */ 0x000B, 0x0009,  // rts ; nop
        });
        Cfg misplaced(spoken);        // a nop between mova and the load: another shape, left alone
        misplaced.run();
        CHECK(misplaced.functions().at(B).jtabs.empty());
        const BootFile lines = program({
            /* 00 */ 0xE102,          // mov #2,r1
            /* 02 */ 0x2448,          // tst r4,r4
            /* 04 */ 0x8910,          // bt 0x28
            /* 06 */ 0x0009, 0x0009, 0x0009, 0x0009, 0x0009,
            /* 10 */ 0x0009,
            /* 12 */ 0x3516,          // cmp/hi r1,r5
            /* 14 */ 0x8908,          // bt 0x28
            /* 16 */ 0xC702,          // mova 0x20,r0
            /* 18 */ 0x015C,          // mov.b @(r0,r5),r1
            /* 1a */ 0x611C,          // extu.b r1,r1
            /* 1c */ 0x0123,          // braf r1
            /* 1e */ 0x0009,
            /* 20 */ 0x0804, 0x0006,  // 0x24, 0x28, 0x26, and a zero (padding)
            /* 24 */ 0xE001,          // mov #1,r0
            /* 26 */ 0xE002,          // mov #2,r0
            /* 28 */ 0x000B, 0x0009,  // rts ; nop
        });
        Cfg spoken_cfg(lines);
        spoken_cfg.run();
        const Function& fn = spoken_cfg.functions().at(B);
        CHECK(fn.itails.empty() && fn.jtabs.size() == 1);
        CHECK(spoken_cfg.blind_switches().empty());  // (three labels, as the compare with 2 allows)
        if (fn.jtabs.size() == 1) CHECK((fn.jtabs[0].targets == std::vector<uint32_t>{B + 0x24, B + 0x28, B + 0x26}));
        // The delayed branch, and offsets of two bytes scaled after the mova.
        const BootFile delayed = program({
            /* 00 */ 0xE112,          // mov #18,r1
            /* 02 */ 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009,
            /* 10 */ 0x3216,          // cmp/hi r1,r2
            /* 12 */ 0x8D09,          // bt.s 0x28
            /* 14 */ 0x6EF3,          // mov r15,r14
            /* 16 */ 0xC702,          // mova 0x20,r0
            /* 18 */ 0x322C,          // add r2,r2
            /* 1a */ 0x012D,          // mov.w @(r0,r2),r1
            /* 1c */ 0x0123,          // braf r1
            /* 1e */ 0x0009,
            /* 20 */ 0x0008, 0x0006,  // 0x28, 0x26
            /* 24 */ 0x0009,          // (padding: an odd target)
            /* 26 */ 0xE001,          // mov #1,r0
            /* 28 */ 0x000B, 0x0009,  // rts ; nop
        });
        Cfg delayed_cfg(delayed);
        delayed_cfg.run();
        const Function& d = delayed_cfg.functions().at(B);
        CHECK(d.itails.empty() && d.jtabs.size() == 1);
        if (d.jtabs.size() == 1) CHECK((d.jtabs[0].targets == std::vector<uint32_t>{B + 0x28, B + 0x26}));
        // Its compare allows 19: a table cut short is told, not lifted without a word.
        CHECK(d.odd_tables == (std::map<uint32_t, uint32_t>{{B + 0x1C, 19u}}) && delayed_cfg.blind_switches().size() == 1);
        // A bound no analysis knows (an argument's), and the default's code straight after the table,
        // named by no entry: its bytes aren't read as labels.
        const BootFile after_default = program({
            0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009,
            /* 10 */ 0x3566,          // cmp/hi r6,r5
            /* 12 */ 0x8906,          // bt 0x22
            /* 14 */ 0xC702,          // mova 0x20,r0
            /* 16 */ 0x015C,          // mov.b @(r0,r5),r1
            /* 18 */ 0x611C,          // extu.b r1,r1
            /* 1a */ 0x0123,          // braf r1
            /* 1c */ 0x0009, 0x0009,
            /* 20 */ 0x0C0A,          // 0x28, 0x2a
            /* 22 */ 0x0E0C,          // mov.b @(r0,r0),r14 (as labels: 0x2a, 0x2c)
            /* 24 */ 0x000B, 0x0009,  // rts ; nop
            /* 28 */ 0xE001,          // mov #1,r0
            /* 2a */ 0x000B, 0x0009,  // rts ; nop
        });
        Cfg default_cfg(after_default);
        default_cfg.run();
        const Function& w = default_cfg.functions().at(B);
        CHECK(w.itails.empty() && w.jtabs.size() == 1 && default_cfg.blind_switches().empty());
        if (w.jtabs.size() == 1) CHECK((w.jtabs[0].targets == std::vector<uint32_t>{B + 0x28, B + 0x2A}));
        // Such a bound, and a label before the table: what was cut off is told.
        const BootFile backward = program({
            0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009,
            /* 10 */ 0x3566,          // cmp/hi r6,r5
            /* 12 */ 0x8906,          // bt 0x22
            /* 14 */ 0xC701,          // mova 0x1c,r0
            /* 16 */ 0x015C,          // mov.b @(r0,r5),r1
            /* 18 */ 0x0123,          // braf r1
            /* 1a */ 0x0009,
            /* 1c */ 0x0406, 0x06E4,  // 0x22, 0x20, 0x00, 0x22
            /* 20 */ 0xE001,          // mov #1,r0
            /* 22 */ 0x000B, 0x0009,  // rts ; nop
        });
        Cfg backward_cfg(backward);
        backward_cfg.run();
        CHECK(backward_cfg.functions().at(B).odd_tables == (std::map<uint32_t, uint32_t>{{B + 0x18, 0u}}));
        CHECK(backward_cfg.blind_switches().size() == 1);
        // Branches run through, their index masked and scaled at once, with work in their slots
        // (18 Wheeler's 0x8C13F91E).
        const BootFile branches = program({
            /* 00 */ 0x6043,          // mov r4,r0
            /* 02 */ 0xC904,          // and #4,r0
            /* 04 */ 0x0023,          // braf r0
            /* 06 */ 0x0009,
            /* 08 */ 0xA002, 0x0009,  // bra 0x10 ; nop
            /* 0c */ 0xA002, 0x4F22,  // bra 0x14 ; sts.l pr,@-r15
            /* 10 */ 0x000B, 0x0009,  // rts ; nop
            /* 14 */ 0x000B, 0x4F26,  // rts ; lds.l @r15+,pr
        });
        Cfg branch_cfg(branches);
        branch_cfg.run();
        const Function& b = branch_cfg.functions().at(B);
        CHECK(b.itails.empty() && b.jtabs.size() == 1);
        if (b.jtabs.size() == 1) CHECK((b.jtabs[0].targets == std::vector<uint32_t>{B + 0x08, B + 0x0C}));
    }
    {
        // The compare bounds the signed byte table across two scheduled literal loads.
        const BootFile byte_switch = program({0xE103, 0x3216, 0xD308, 0xD408, 0x890B, 0xC702, 0x022C, 0x0223,
                                               0x0009, 0x0009, 0x0806, 0x0E0A, 0xE001, 0xE002, 0xE003, 0x0009,
                                               0xE004, 0x000B, 0x0009, 0x0009, 0x1234, 0x5678});
        Cfg byte_cfg(byte_switch);
        byte_cfg.run();
        const Function& fn = byte_cfg.functions().at(B);
        CHECK(fn.jtabs.size() == 1);
        if (fn.jtabs.size() == 1) {
            CHECK(fn.jtabs[0].entry == 1 && fn.jtabs[0].table == B + 0x14);
            CHECK(fn.jtabs[0].targets == std::vector<uint32_t>({B + 0x18, B + 0x1A, B + 0x1C, B + 0x20}));
        }
        CHECK(Lifter(byte_cfg).lift(fn).ok);
    }
    {
        // The accepted path copies and doubles the selector. The first case loops back.
        const BootFile word_switch = program({0xE102, 0x3916, 0x8B01, 0xA00D, 0x0009, 0x6293, 0xC702, 0x322C,
                                               0x012D, 0x0123, 0x0009, 0x0009, 0xFFEA, 0x000C, 0x000E, 0x0009,
                                               0xE001, 0xE002, 0xE000, 0x000B, 0x0009});
        Cfg word_cfg(word_switch);
        word_cfg.run();
        const Function& fn = word_cfg.functions().at(B);
        CHECK(fn.jtabs.size() == 1);
        if (fn.jtabs.size() == 1) {
            CHECK(fn.jtabs[0].entry == 2 && fn.jtabs[0].table == B + 0x18);
            CHECK(fn.jtabs[0].targets == std::vector<uint32_t>({B, B + 0x22, B + 0x24}));
        }
        CHECK(Lifter(word_cfg).lift(fn).ok);
    }
    {
        const BootFile branches = program({0xC901, 0x4008, 0x0023, 0x0009, 0xA002, 0x0009, 0xA003, 0x0009,
                                            0xE005, 0x000B, 0x0009, 0xE006, 0x000B, 0x0009});
        Cfg branch_cfg(branches);
        branch_cfg.run();
        const Function& fn = branch_cfg.functions().at(B);
        CHECK(fn.jtabs.size() == 1);
        if (fn.jtabs.size() == 1) {
            CHECK(fn.jtabs[0].entry == 0 && fn.jtabs[0].table == B + 8);
            CHECK(fn.jtabs[0].targets == std::vector<uint32_t>({B + 8, B + 12}));
        }
        CHECK(Lifter(branch_cfg).lift(fn).ok);
    }
    {
        std::vector<uint8_t> bytes(0xA0);
        const auto put = [&](size_t offset, uint16_t word) {
            bytes[offset] = static_cast<uint8_t>(word);
            bytes[offset + 1] = static_cast<uint8_t>(word >> 8);
        };
        const uint16_t code[] = {0xE101, 0x6233, 0x7201, 0x3216, 0x8946, 0xC702, 0x012C, 0x611C,
                                 0x0123, 0x0009, 0x8884};
        for (size_t i = 0; i < std::size(code); ++i) put(i * 2, code[i]);
        put(0x98, 0x000B), put(0x9A, 0x0009);
        put(0x9C, 0x000B), put(0x9E, 0x0009);
        const auto boot_unsigned = BootFile::parse(bytes);
        CHECK(boot_unsigned.has_value());
        if (boot_unsigned) {
            Cfg unsigned_cfg(*boot_unsigned);
            unsigned_cfg.run();
            const Function& fn = unsigned_cfg.functions().at(B);
            CHECK(fn.jtabs.size() == 1);
            if (fn.jtabs.size() == 1)
                CHECK(fn.jtabs[0].targets == std::vector<uint32_t>({B + 0x98, B + 0x9C}));
            CHECK(Lifter(unsigned_cfg).lift(fn).ok);
        }
    }
    if (fns.size() == 5) {
        const auto origin = [&](uint32_t a) { return fns.contains(B + a) ? fns.at(B + a).origin : Origin::Gap; };
        CHECK(fns.contains(B) && origin(0x00) == Origin::Entry);
        CHECK(fns.contains(B + 0x10) && origin(0x10) == Origin::Call);
        CHECK(fns.contains(B + 0x40) && origin(0x40) == Origin::TailCall);
        CHECK(fns.contains(B + 0x50) && origin(0x50) == Origin::Literal);
        CHECK(fns.contains(B + 0x54) && origin(0x54) == Origin::Gap);
    }
    if (fns.contains(B)) {
        const Function& f = fns.at(B);
        CHECK(f.calls.size() == 1 && f.calls.at(B + 0x02) == B + 0x10);
        CHECK(f.insns.size() == 5 && f.slots.size() == 2 && f.returns && f.end == B + 0x0A);
        CHECK(f.literals.size() == 1 && f.literals.at(B + 0x0C) == 4);
    }
    if (fns.contains(B + 0x10)) {
        const Function& f = fns.at(B + 0x10);
        CHECK(f.jtabs.size() == 1);
        if (f.jtabs.size() == 1) {
            CHECK(f.jtabs[0].at == B + 0x20 && f.jtabs[0].table == B + 0x24);
            CHECK(f.jtabs[0].targets == std::vector<uint32_t>({B + 0x2A, B + 0x2C, B + 0x30}));
        }
        CHECK(f.movas.empty());  // the mova is the table's, not a literal's
        CHECK(f.tails.size() == 1 && f.tails.at(B + 0x32) == B + 0x40);
        CHECK(f.itails.empty() && f.clean() && f.returns);
        CHECK(f.leaders.contains(B + 0x2A) && f.leaders.contains(B + 0x2C) && f.leaders.contains(B + 0x30) &&
              f.leaders.contains(B + 0x18));
    }
    CHECK(cfg.suspects().empty());
    CHECK(cfg.rejected() == std::vector<uint32_t>({B + 0x5A}));
    const Coverage c = cfg.coverage();
    CHECK(c.lo == B && c.hi == B + 0x5A && c.after == 4 && c.before == 0);
    CHECK(c.literal == 12 && c.table == 6 && c.padding == 14 && c.unknown == 0);
    CHECK(c.code + c.literal + c.table + c.padding == 0x5A);
    CHECK(cfg.to_json().contains("\"origin\": \"literal pointer\""));
    CHECK(percent(1, 3, 2) == "33.33%" && percent(2, 3, 0) == "67%" && percent(0, 0, 1) == "n/a");

    // Constants where paths join: the same value on both is kept, different values aren't.
    const auto join = [](unsigned second_literal_load) {
        return program({
            /* 00 */ 0xD103,   // mov.l 0x10,r1
            /* 02 */ 0x8900,   // bt 0x06
            /* 04 */ second_literal_load,
            /* 06 */ 0x410B,   // jsr @r1
            /* 08 */ 0x0009,   // nop
            /* 0a */ 0x000B,   // rts
            /* 0c */ 0x0009,   // nop
            /* 0e */ 0x0000,
            /* 10 */ 0x0018, 0x8C01,
            /* 14 */ 0x001C, 0x8C01,
            /* 18 */ 0x000B, 0x0009,
            /* 1c */ 0x000B, 0x0009,
        });
    };
    {
        const BootFile same = join(0xD102);       // mov.l 0x10,r1 again
        const Function f = Cfg(same).explore(B, same.end());
        CHECK(f.calls.size() == 1 && f.icalls.empty());
        const BootFile different = join(0xD103);  // mov.l 0x14,r1
        const Function g = Cfg(different).explore(B, different.end());
        CHECK(g.calls.empty() && g.icalls == std::vector<uint32_t>({B + 0x06}));
        // A call forgets every register: the second jsr isn't resolved.
        const BootFile twice = program({0xD103, 0x410B, 0x0009, 0x410B, 0x0009, 0x000B, 0x0009, 0x0000, 0x000A, 0x8C01});
        const Function h = Cfg(twice).explore(B, twice.end());
        CHECK(h.calls.size() == 1 && h.icalls == std::vector<uint32_t>({B + 0x06}));
    }
    // Delay slots: a branch can't sit in one; a branch into one is recorded.
    {
        const BootFile nested = program({0xA000, 0xA000, 0x0009, 0x000B, 0x0009});  // bra ; bra
        const Function f = Cfg(nested).explore(B, nested.end());
        CHECK(f.bad_slots == std::vector<uint32_t>({B}) && !f.clean());
        // bf 0x04 ; bra 0x06 ; (04, the slot) nop ; (06) rts ; nop
        const BootFile into = program({0x8B00, 0xA000, 0x0009, 0x000B, 0x0009});
        const Function g = Cfg(into).explore(B, into.end());
        CHECK(g.slot_targets == std::vector<uint32_t>({B + 0x04}) && !g.clean());
        // The slot runs before the jump but after it reads its register:
        // jmp @r1 with "mov #0,r1" in the slot still goes where r1 pointed
        // (and a jump forward through a constant is a tail call).
        const BootFile order = program({0xD101, 0x412B, 0xE100, 0x0000, 0x000C, 0x8C01, 0x000B, 0x0009});
        const Function h = Cfg(order).explore(B, order.end());
        CHECK(h.clean() && h.insns.size() == 3 && h.tails.size() == 1 && h.tails.at(B + 0x02) == B + 0x0C);
    }
    // Reaching a word that isn't an instruction, and running off the image.
    {
        const BootFile junk = program({0x0009, 0xFFFF});
        CHECK(Cfg(junk).explore(B, junk.end()).bad == std::vector<uint32_t>({B + 2}));
        const BootFile off = program({0x0009, 0x0009});
        CHECK(Cfg(off).explore(B, off.end()).bad == std::vector<uint32_t>({B + 2}));
    }

    // A forward bra once PR is restored is a tail call; without that it is a branch.
    {
        // sts.l pr,@-r15 ; bra 0x0a ; lds.l @r15+,pr ; rts ; nop ; (0a) rts ; nop
        const BootFile tail = program({0x4F22, 0xA002, 0x4F26, 0x000B, 0x0009, 0x000B, 0x0009});
        const Function f = Cfg(tail).explore(B, tail.end());
        CHECK(f.tails.size() == 1 && f.tails.at(B + 0x02) == B + 0x0A && f.insns.size() == 3);
        const BootFile branch = program({0x4F22, 0xA002, 0x0009, 0x000B, 0x0009, 0x000B, 0x0009});
        const Function g = Cfg(branch).explore(B, branch.end());
        CHECK(g.tails.empty() && g.insns.size() == 5 && g.returns);
    }
    // A function known only from a pointer in data, a run of data that code
    // refers to, and candidates in it that must be turned down.
    {
        const BootFile boot2 = program({
            /* 00 main */ 0xD103,  // mov.l 0x10,r1     (the address of data at 0x30)
            /* 02 */ 0xB01D,       // bsr 0x40
            /* 04 */ 0x0009,       // nop
            /* 06 */ 0x000B,       // rts
            /* 08 */ 0x0009,       // nop
            /* 0a */ 0x0000, 0x0000, 0x0000,
            /* 10 */ 0x0030, 0x8C01,
            /* 14 F */ 0xE000,     // mov #0,r0         (only a pointer in the data names F)
            /* 16 */ 0x000B,       // rts
            /* 18 */ 0x0009,       // nop
            /* 1a */ 0x0000,
            /* 1c */ 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
            /* 30 */ 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
            /* 38 */ 0x0014, 0x8C01,  // a pointer to F
            /* 3c */ 0xFFFF, 0xFFFF,
            /* 40 H */ 0x000B,     // rts
            /* 42 */ 0x0009,       // nop
        });
        Cfg cfg2(boot2);
        cfg2.run();
        const auto& fns2 = cfg2.functions();
        CHECK(fns2.size() == 3);
        CHECK(fns2.contains(B + 0x14) && fns2.at(B + 0x14).origin == Origin::DataPointer);
        CHECK(fns2.contains(B + 0x40) && fns2.at(B + 0x40).origin == Origin::Call);
        CHECK(cfg2.rejected() == std::vector<uint32_t>({B + 0x1C, B + 0x30}));
        const Coverage c2 = cfg2.coverage();
        CHECK(c2.lo == B && c2.hi == B + 0x44);
        CHECK(c2.code == 20 && c2.literal == 4 && c2.padding == 6 && c2.data == 38 && c2.data_runs == 1);
        CHECK(c2.data_references == 1 && c2.dead == 0 && c2.unknown == 0);
        CHECK(cfg2.trial(B + 0x1C).contains("would be rejected"));
        CHECK(cfg2.trial(B + 0x14).contains("already a function"));
    }
    // A function after nop padding inside unclaimed data, known only from a
    // pointer to it (18 Wheeler's 0x8C0A44C0); the same padding after a `bra`
    // is a label inside a function and isn't a start.
    {
        const BootFile padded = program({
            /* 00 */ 0x000B, 0x0009,  // rts ; nop
            /* 04 */ 0xFFFF, 0xFFFF,  // data no code loads
            /* 08 */ 0x0009, 0x0009,  // padding
            /* 0c F */ 0xE000,        // mov #0,r0
            /* 0e */ 0x000B, 0x0009,  // rts ; nop
            /* 12 */ 0xFFFF,
            /* 14 */ 0x000C, 0x8C01,  // a pointer to F
        });
        Cfg cfg4(padded);
        cfg4.run();
        CHECK(cfg4.functions().size() == 2);
        CHECK(cfg4.functions().contains(B + 0x0C) && cfg4.functions().at(B + 0x0C).origin == Origin::DataPointer);
        const BootFile label = program({
            /* 00 */ 0x000B, 0x0009,
            /* 04 */ 0xFFFF,
            /* 06 */ 0xA002, 0x0009,  // bra 0x10 ; nop
            /* 0a */ 0x0009,
            /* 0c */ 0xE000, 0x000B, 0x0009,
            /* 12 */ 0xFFFF,
            /* 14 */ 0x000C, 0x8C01,
        });
        Cfg cfg5(label);
        cfg5.run();
        CHECK(!cfg5.functions().contains(B + 0x0C));
    }
    // Bytes a function jumps over and nothing refers to are dead, not unknown.
    {
        // bra 0x0a ; nop ; six bytes of junk ; (0a) rts ; nop
        const BootFile over = program({0xA003, 0x0009, 0xFFFF, 0xFFFF, 0xFFFF, 0x000B, 0x0009});
        Cfg cfg3(over);
        cfg3.run();
        const Coverage c3 = cfg3.coverage();
        CHECK(cfg3.functions().size() == 1 && c3.code == 8 && c3.dead == 6 && c3.unknown == 0);
    }
    // A function falling into the one it tail-calls, once its epilogue is done (the game's
    // 0x8C07D9E6 into 0x8C07DB88): a call from code found later makes the second one a function
    // of its own, and the caller is kept though the first runs into it.
    {
        const BootFile fall = program({
            /* 00 main */ 0xD102,  // mov.l 0x0c,r1     (the address of X)
            /* 02 */ 0x410B,       // jsr @r1
            /* 04 */ 0x0009,       // nop
            /* 06 */ 0x000B,       // rts
            /* 08 */ 0x0009,       // nop
            /* 0a */ 0x0000,
            /* 0c */ 0x0010, 0x8C01,
            /* 10 X */ 0x4F22,     // sts.l pr,@-r15
            /* 12 */ 0xE001,       // mov #1,r0
            /* 14 */ 0x4F26,       // lds.l @r15+,pr    (and on into Y)
            /* 16 Y */ 0xE002,     // mov #2,r0
            /* 18 */ 0x000B,       // rts
            /* 1a */ 0x0009,       // nop
            /* 1c Z */ 0x4F22,     // sts.l pr,@-r15    (the gap after X: nothing else names it)
            /* 1e */ 0xBFFA,       // bsr 0x16          (Y, inside X until now)
            /* 20 */ 0x0009,       // nop
            /* 22 */ 0x4F26,       // lds.l @r15+,pr
            /* 24 */ 0x000B,       // rts
            /* 26 */ 0x0009,       // nop
        });
        Cfg cfg4(fall);
        cfg4.run();
        const auto& fns4 = cfg4.functions();
        CHECK(fns4.size() == 4);
        CHECK(fns4.contains(B + 0x16) && fns4.at(B + 0x16).origin == Origin::Call);
        CHECK(fns4.contains(B + 0x1C) && fns4.at(B + 0x1C).origin == Origin::Gap);
        CHECK(fns4.contains(B + 0x10) && fns4.at(B + 0x10).falls_into == B + 0x16 && fns4.at(B + 0x10).end == B + 0x16);
        CHECK(cfg4.coverage().unknown == 0);
    }

    // A callback rejected before another callback reveals a shared tail entry
    // must be reconsidered. The first callback is too long to be an entry stub.
    {
        const BootFile late = program({
            /* 00 */ 0xD103, 0x410B, 0x0009, 0xD203, 0xD303, 0x000B, 0x0009, 0x0000,
            /* 10 */ 0x0020, 0x8C01, 0x0030, 0x8C01, 0x0050, 0x8C01, 0xFFFF, 0xFFFF,
            /* 20 X */ 0x4F22, 0xE001, 0x4F26,
            /* 26 Y */ 0xE002, 0x000B, 0x0009, 0xFFFF, 0xFFFF,
            /* 30 A */ 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009,
            /* 40 */ 0xAFF1, 0x0009, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
            /* 50 B */ 0x4F22, 0xBFE8, 0x0009, 0x4F26, 0x000B, 0x0009,
        });
        Cfg cfg_late(late);
        cfg_late.run();
        const auto& found = cfg_late.functions();
        CHECK(found.size() == 5);
        CHECK(found.contains(B + 0x26));
        CHECK(found.contains(B + 0x30));
        if (found.contains(B + 0x30)) CHECK(found.at(B + 0x30).tails.at(B + 0x40) == B + 0x26);
        CHECK(std::ranges::find(cfg_late.rejected(), B + 0x30) == cfg_late.rejected().end());
    }

    // Entries known only from a pointer the code keeps (issue #12's callback): a function is split
    // at one when nothing it does changes. C, after the C library's copy at 0x8C11BAE0, branches
    // past its second entry E, so the cut at E needs another at F; C2's E2 is inside a loop that
    // would cross the cut, and stays inside C2.
    {
        const BootFile kept = program({
            /* 00 main */ 0xD104,  // mov.l 0x14,r1     (C)
            /* 02 */ 0x410B,       // jsr @r1
            /* 04 */ 0x0009,       // nop
            /* 06 */ 0xD104,       // mov.l 0x18,r1     (C2)
            /* 08 */ 0x410B,       // jsr @r1
            /* 0a */ 0x0009,       // nop
            /* 0c */ 0xD203,       // mov.l 0x1c,r2     (E: kept, never called here)
            /* 0e */ 0xD304,       // mov.l 0x20,r3     (E2: likewise)
            /* 10 */ 0x000B,       // rts
            /* 12 */ 0x0009,       // nop
            /* 14 */ 0x0030, 0x8C01, 0x0050, 0x8C01, 0x0038, 0x8C01, 0x0052, 0x8C01,
            /* 24 */ 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
            /* 30 C */ 0xC807,     // tst #7,r0
            /* 32 */ 0x8B04,       // bf 0x3e
            /* 34 */ 0x7401,       // add #1,r4
            /* 36 */ 0x7401,       // add #1,r4         (and on into E)
            /* 38 E */ 0x7402,     // add #2,r4
            /* 3a */ 0x000B,       // rts
            /* 3c */ 0x0009,       // nop
            /* 3e F */ 0x7403,     // add #3,r4
            /* 40 */ 0x000B,       // rts
            /* 42 */ 0x0009,       // nop
            /* 44 */ 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
            /* 50 C2 */ 0x7401,    // add #1,r4
            /* 52 E2 */ 0x4510,    // dt r5
            /* 54 */ 0x8BFC,       // bf 0x50           (back across E2)
            /* 56 */ 0x000B,       // rts
            /* 58 */ 0x0009,       // nop
        });
        Cfg cfg_kept(kept);
        cfg_kept.run();
        const auto& split = cfg_kept.functions();
        CHECK(split.size() == 5);
        CHECK(split.contains(B + 0x38) && split.at(B + 0x38).origin == Origin::Literal);
        CHECK(split.contains(B + 0x3E) && split.at(B + 0x3E).origin == Origin::TailCall);
        if (split.contains(B + 0x30)) {
            const Function& first = split.at(B + 0x30);
            CHECK(first.end == B + 0x38 && first.falls_into == B + 0x38 && first.tails.size() == 1 &&
                  first.tails.at(B + 0x32) == B + 0x3E);
        }
        CHECK(!split.contains(B + 0x52) && split.contains(B + 0x50) && split.at(B + 0x50).end == B + 0x5A);
        CHECK(cfg_kept.trial(B + 0x52).contains("can't be split"));
    }
    // A function that restores PR, sets the next one's argument and runs into it (the game's
    // 0x8C0715E0: lds.l @r15+,pr; mov #0,r4, into 0x8C07160A) has its epilogue done.
    {
        const BootFile args = program({
            /* 00 main */ 0xD102,  // mov.l 0x0c,r1     (Y)
            /* 02 */ 0x410B,       // jsr @r1
            /* 04 */ 0x0009,       // nop
            /* 06 */ 0xD202,       // mov.l 0x10,r2     (X: kept, never called here)
            /* 08 */ 0x000B,       // rts
            /* 0a */ 0x0009,       // nop
            /* 0c */ 0x001C, 0x8C01, 0x0014, 0x8C01,
            /* 14 X */ 0x4F22,     // sts.l pr,@-r15
            /* 16 */ 0xE001,       // mov #1,r0
            /* 18 */ 0x4F26,       // lds.l @r15+,pr
            /* 1a */ 0xE400,       // mov #0,r4         (and on into Y)
            /* 1c Y */ 0xE002,     // mov #2,r0
            /* 1e */ 0x000B,       // rts
            /* 20 */ 0x0009,       // nop
        });
        Cfg cfg_args(args);
        cfg_args.run();
        const auto& with_args = cfg_args.functions();
        CHECK(with_args.size() == 3);
        CHECK(with_args.contains(B + 0x14) && with_args.at(B + 0x14).origin == Origin::Literal &&
              with_args.at(B + 0x14).falls_into == B + 0x1C);
    }

    // Callbacks known only from a pointer that set the next function's arguments and run into it:
    // X after a call, its epilogue followed by loads from memory (the game's 0x8C0657D4 into
    // 0x8C06581C); W with no frame, too long for an entry stub (0x8C06DA60 into 0x8C06DA74). One
    // that arrives with the stack moved, r8 changed or PR lost isn't a function.
    {
        const auto run_into = [&](std::initializer_list<uint16_t> callback) {
            std::vector<uint16_t> words = {
                /* 00 main */ 0xD102,  // mov.l 0x0c,r1     (Y)
                /* 02 */ 0x410B,       // jsr @r1
                /* 04 */ 0x0009,       // nop
                /* 06 */ 0xD402,       // mov.l 0x10,r4     (the callback: handed on)
                /* 08 */ 0x000B,       // rts
                /* 0a */ 0x0009,       // nop
                /* 0c */ 0, 0x8C01, 0x0018, 0x8C01,
                /* 14 */ 0xFFFF, 0xFFFF,
            };
            words.insert(words.end(), callback);
            const uint32_t next = static_cast<uint32_t>(words.size() * 2);
            words[6] = static_cast<uint16_t>(next);
            words.insert(words.end(), {uint16_t{0xE002}, uint16_t{0x000B}, uint16_t{0x0009}});  // Y: mov #2,r0 ; rts ; nop
            const BootFile image = program_of(words);
            Cfg into(image);
            into.run();
            const auto& found = into.functions();
            return found.size() == 3 && found.contains(B + 0x18) && found.at(B + 0x18).origin == Origin::Literal &&
                   found.at(B + 0x18).falls_into == B + next;
        };
        // sts.l pr,@-r15 ; mov.l @r4,r2 ; jsr @r2 ; mov #0,r4 ; lds.l @r15+,pr ; mov.l @r5,r4
        CHECK(run_into({0x4F22, 0x6242, 0x420B, 0xE400, 0x4F26, 0x6452}));
        // Ten instructions, no frame.
        CHECK(run_into({0xE302, 0xE548, 0x6242, 0x2522, 0x7504, 0x2532, 0x7504, 0x2522, 0x6533, 0x6423}));
        CHECK(!run_into({0x2F86, 0xE302, 0xE548, 0x6242, 0x2522, 0x7504, 0x2532, 0x7504, 0x2522, 0x6533}));  // mov.l r8,@-r15
        CHECK(!run_into({0xE802, 0xE548, 0x6242, 0x2522, 0x7504, 0x2532, 0x7504, 0x2522, 0x6533, 0x6423}));  // mov #2,r8
        CHECK(!run_into({0x6242, 0x420B, 0xE400, 0xE302, 0xE548, 0x7504, 0x7504, 0x6533, 0x6423}));          // a call, PR lost
    }
    // Zero padding up to a function's 32-byte boundary inside unclaimed data (18 Wheeler's
    // 0x8C076E60), known only from a pointer to it; zeros anywhere else are data.
    {
        const auto after_zeros = [&](size_t at) {
            std::vector<uint16_t> words = {0x000B, 0x0009, 0xFFFF, 0xFFFF};
            words.resize(at / 2, 0);
            words.insert(words.end(), {uint16_t{0xE000}, uint16_t{0x000B}, uint16_t{0x0009}, uint16_t{0xFFFF}});  // F: mov #0,r0 ; rts ; nop
            words.insert(words.end(), {static_cast<uint16_t>(at), uint16_t{0x8C01}});
            const BootFile image = program_of(words);
            Cfg zeros(image);
            zeros.run();
            const auto& found = zeros.functions();
            return found.contains(B + static_cast<uint32_t>(at)) &&
                   found.at(B + static_cast<uint32_t>(at)).origin == Origin::DataPointer;
        };
        CHECK(after_zeros(0x20));
        CHECK(!after_zeros(0x18));
    }

    // A literal the code reads through is a pointer to data, not a function, however cleanly the
    // bytes there decode (18 Wheeler's European disc had seven such functions):
    // mov.l L,r1 ; mov.l @r1,r1 ; rts ; nop ; L: 0x8C010010 ; (0c) 0xFFFF 0xFFFF ; (10) rts ; nop
    {
        const BootFile data = program({0xD101, 0x6112, 0x000B, 0x0009, 0x0010, 0x8C01, 0xFFFF, 0xFFFF, 0x000B, 0x0009});
        Cfg dc(data);
        dc.run();
        CHECK(dc.functions().contains(B));
        CHECK(!dc.functions().contains(B + 0x10) || dc.functions().at(B + 0x10).origin != Origin::Literal);
        // The same pointer handed on (mov.l L,r4 ; rts ; nop) is still taken as a function's.
        const BootFile passed = program({0xD401, 0x000B, 0x0009, 0x0009, 0x0010, 0x8C01, 0xFFFF, 0xFFFF, 0x000B, 0x0009});
        Cfg pc(passed);
        pc.run();
        CHECK(pc.functions().contains(B + 0x10) && pc.functions().at(B + 0x10).origin == Origin::Literal);
        // Handed on, but the bytes there use r0 as an address before anything sets it
        // (`mov.w r0,@(r0,r0)`, 0x0005, as at 18 Wheeler's 0x8C198498): data.
        const BootFile junk = program({0xD401, 0x000B, 0x0009, 0x0009, 0x0010, 0x8C01, 0xFFFF, 0xFFFF, 0x0005, 0x000B, 0x0009});
        Cfg jc(junk);
        jc.run();
        CHECK(!jc.functions().contains(B + 0x10) || jc.functions().at(B + 0x10).origin != Origin::Literal);
        // Set first (mov #0,r0 ; mov.w r0,@(r0,r0) ; rts ; nop): code.
        const BootFile set = program({0xD401, 0x000B, 0x0009, 0x0009, 0x0010, 0x8C01, 0xFFFF, 0xFFFF, 0xE000, 0x0005, 0x000B, 0x0009});
        Cfg sc(set);
        sc.run();
        CHECK(sc.functions().contains(B + 0x10) && sc.functions().at(B + 0x10).origin == Origin::Literal);
    }

    // Floating-point mode: FPSCR's PR, SZ and FR followed through the function.
    {
        using Modes = std::vector<std::pair<uint32_t, uint8_t>>;
        // A mode as fp_modes stores it: the bits, all three known.
        const auto all_known = [](unsigned bits) { return static_cast<uint8_t>(bits | kFpAll << 4); };
        const auto at = [](uint32_t pc, uint8_t mode) { return std::pair<uint32_t, uint8_t>(pc, mode); };
        const auto fp = [](std::initializer_list<unsigned> words) {
            const BootFile image = program(words);
            return Cfg(image).explore(0x8C010000u, image.end());
        };
        // The compiler's change of precision: sts fpscr ; or/and mask ; lds fpscr.
        const auto precision = [&](unsigned in_double) {
            return fp({
                /* 00 */ 0x006A,  // sts fpscr,r0
                /* 02 */ 0xD105,  // mov.l 0x18,r1      (0x00080000: PR)
                /* 04 */ 0x201B,  // or r1,r0
                /* 06 */ 0x406A,  // lds r0,fpscr
                /* 08 */ in_double,
                /* 0a */ 0x006A,  // sts fpscr,r0
                /* 0c */ 0xD103,  // mov.l 0x1c,r1      (0xFFF7FFFF)
                /* 0e */ 0x2019,  // and r1,r0
                /* 10 */ 0x406A,  // lds r0,fpscr
                /* 12 */ 0xF210,  // fadd fr1,fr2       (single again)
                /* 14 */ 0x000B, 0x0009, 0x0000, 0x0008, 0xFFFF, 0xFFF7,
            });
        };
        const Function f = precision(0xF210);  // fadd fr1,fr2
        CHECK(f.fp_modes == Modes({at(B + 0x08, all_known(kFpPr)), at(B + 0x12, all_known(0))}));
        CHECK(f.fp_unknown.empty() && f.fp_wrong.empty() && f.fp_leaks.empty() && f.changes_fp_mode);
        // fipr is single precision only: reached with PR set, it is wrong.
        const Function g = precision(0xF0ED);
        CHECK(g.fp_wrong == std::vector<uint32_t>({B + 0x08}) && g.fp_unknown.empty());
        // fcnvsd is double precision only: with PR set it is right.
        const Function g2 = precision(0xF0AD);
        CHECK(g2.fp_wrong.empty() && g2.fp_unknown.empty());

        // fschg ; fmov fr0,fr1 ; fschg ; rts ; nop
        const Function h = fp({0xF3FD, 0xF10C, 0xF3FD, 0x000B, 0x0009});
        CHECK(h.fp_modes == Modes({at(B + 0x02, all_known(kFpSz))}) && h.fp_leaks.empty() && h.changes_fp_mode);
        // Returning with the mode changed: that is the function's exit mode, which its callers go on in.
        const Function ex = fp({0xF3FD, 0x000B, 0x0009});  // fschg ; rts ; nop
        CHECK(ex.fp_leaks.empty() && ex.fp_exit_seen && ex.fp_exit == kFpSz && ex.fp_exit_known == kFpAll);
        // So does calling out in a changed mode; after the call the mode is the entry mode again.
        const Function call = fp({0xFBFD, 0xB002, 0x0009, 0xF10C, 0x000B, 0x0009});  // frchg ; bsr ; nop ; fmov ; rts ; nop
        CHECK(call.fp_leaks == std::vector<uint32_t>({B + 0x02}));
        CHECK(call.fp_modes == Modes({at(B + 0x06, all_known(0))}));
        // A mode loaded from a register nothing is known about: unproven.
        const Function u = fp({0x446A, 0xF210, 0x000B, 0x0009});  // lds r4,fpscr ; fadd ; rts ; nop
        CHECK(u.fp_unknown == std::vector<uint32_t>({B + 0x02}) && u.fp_leaks.empty() && u.fp_exit_known == 0);
        // Saved and restored around a change: sts.l fpscr,@-r15 ; fschg ; lds.l @r15+,fpscr ; fmov ; rts ; nop
        const Function sv = fp({0x4F62, 0xF3FD, 0x4F66, 0xF10C, 0x000B, 0x0009});
        CHECK(sv.fp_modes == Modes({at(B + 0x06, all_known(0))}) && sv.fp_leaks.empty() && sv.fp_unknown.empty());
        // A caller goes on in its callee's exit mode: bsr callee ; nop ; fmov fr0,fr2 ; rts ; nop ;
        // callee: fschg ; rts ; nop. The fmov after the call is a 64-bit move.
        {
            const BootFile two = program({0xB003, 0x0009, 0xF20C, 0x000B, 0x0009, 0xF3FD, 0x000B, 0x0009});
            Cfg cx(two);  // a Cfg keeps a reference to its boot file
            cx.run();
            const Function& caller = cx.functions().at(B);
            CHECK(caller.fp_modes == Modes({at(B + 0x04, all_known(kFpSz))}) && caller.fp_unknown.empty());
            CHECK(caller.fp_exit == kFpSz && caller.fp_exit_known == kFpAll);  // and returns in it too
        }
        // A chain of 24 calls (bsr next ; nop ; rts ; nop), the last returning with SZ set: each
        // round of settling reaches one level further, and the outer callers were left thinking
        // the chain returns in the entry mode after 16 rounds.
        {
            std::vector<uint16_t> words;
            constexpr unsigned kDepth = 24;
            for (unsigned k = 0; k < kDepth; ++k) words.insert(words.end(), {0xB002, 0x0009, 0x000B, 0x0009});
            words.insert(words.end(), {0xF3FD, 0x000B, 0x0009, 0x0009});
            const BootFile chain = program_of(words);
            Cfg cc(chain);
            cc.run();
            for (unsigned k = 0; k <= kDepth; ++k) {
                const auto it = cc.functions().find(B + 8 * k);
                CHECK(it != cc.functions().end());
                if (it != cc.functions().end()) CHECK(it->second.fp_exit == kFpSz && it->second.fp_exit_known == kFpAll);
            }
            // Deeper than the free rounds (80): an outer caller's SZ may end unknown, never known clear.
            std::vector<uint16_t> deep;
            for (unsigned k = 0; k < 80; ++k) deep.insert(deep.end(), {0xB002, 0x0009, 0x000B, 0x0009});
            deep.insert(deep.end(), {0xF3FD, 0x000B, 0x0009, 0x0009});
            const BootFile deep_chain = program_of(deep);
            Cfg cd(deep_chain);
            cd.run();
            for (const auto& [start, fn] : cd.functions()) CHECK(!(fn.fp_exit_known & kFpSz) || (fn.fp_exit & kFpSz));
        }
        // A function calling itself and then flipping SZ (bsr self ; nop ; fschg ; rts ; nop): its
        // exit would flip every round for ever; the rounds end, with SZ unknown.
        {
            const BootFile self = program({0xBFFE, 0x0009, 0xF3FD, 0x000B, 0x0009, 0x0009});
            Cfg cs(self);
            cs.run();
            CHECK(cs.functions().contains(B));
            if (cs.functions().contains(B)) CHECK(!(cs.functions().at(B).fp_exit_known & kFpSz));
        }
        // A function with no floating point has nothing to prove.
        const Function none = fp({0xE000, 0x000B, 0x0009});
        CHECK(none.fp_modes.empty() && !none.changes_fp_mode && none.fp_leaks.empty());
    }

    // What an instruction writes.
    const auto writes = [](uint16_t w) { return sh4::gpr_writes(sh4::decode(w)); };
    CHECK(writes(0x6123) == 1u << 1);                // mov r2,r1
    CHECK(writes(0x6126) == (1u << 1 | 1u << 2));    // mov.l @r2+,r1
    CHECK(writes(0x2126) == 1u << 1);                // mov.l r2,@-r1
    CHECK(writes(0x2122) == 0);                      // mov.l r2,@r1
    CHECK(writes(0x3120) == 0);                      // cmp/eq r2,r1
    CHECK(writes(0x8801) == 0);                      // cmp/eq #1,r0
    CHECK(writes(0xC901) == 1);                      // and #1,r0
    CHECK(writes(0x8412) == 1);                      // mov.b @(2,r1),r0
    CHECK(writes(0x0127) == 0);                      // mul.l r2,r1
    CHECK(writes(0x012F) == (1u << 1 | 1u << 2));    // mac.l @r2+,@r1+
    CHECK(writes(0x4110) == 1u << 1);                // dt r1
    CHECK(writes(0x410B) == 0);                      // jsr @r1
    CHECK(writes(0x012A) == 1u << 1);                // sts pr,r1
    CHECK(writes(0x412A) == 0);                      // lds r1,pr
    CHECK(writes(0xF129) == 1u << 2);                // fmov @r2+,fr1
    CHECK(writes(0xFFFF) == 0);

    // ldc rN,sr may switch register banks: r0-r7's constants are gone after it, so a jsr through r1
    // is an indirect call, not one to the literal loaded before.
    // mov.l L,r1 ; ldc r2,sr ; jsr @r1 ; nop ; rts ; nop ; L: (P0) 0x8c010010 ; (10) rts ; nop
    {
        const BootFile bank = program({0xD102, 0x420E, 0x410B, 0x0009, 0x000B, 0x0009, 0x0010, 0x0C01, 0x000B, 0x0009});
        Cfg bc(bank);
        bc.run();
        const Function& f = bc.functions().at(B);
        CHECK(f.calls.empty() && f.icalls == std::vector<uint32_t>{B + 4});
    }
    // A delay slot also branched to, after the mode changed: fmov there is a 64-bit move as the
    // bra's slot and a 32-bit one as the target. Unproven, so lifted with the mode read at run time.
    // fschg ; bra 0x0a ; fmov fr0,fr1 (slot) ; rts ; nop ; (0a) fschg ; bra 0x04 ; nop
    {
        const BootFile modes = program({0xF3FD, 0xA002, 0xF10C, 0x000B, 0x0009, 0xF3FD, 0xAFFA, 0x0009});
        Cfg mc(modes);
        mc.run();
        const Function& f = mc.functions().at(B);
        CHECK(std::ranges::contains(f.slot_targets, B + 4) && std::ranges::contains(f.fp_unknown, B + 4) && is_dynamic(f));
    }
    // One pool word read by mov.l and by mov.w: claimed as the longword, whichever comes first.
    // mov.l L,r2 ; mov.w L,r1 ; rts ; nop ; L: .long
    {
        const BootFile both = program({0xD201, 0x9101, 0x000B, 0x0009, 0x1234, 0x5678});
        Cfg lc(both);
        lc.run();
        const Function& f = lc.functions().at(B);
        CHECK(f.literals.size() == 1 && f.literals.contains(B + 8) && f.literals.at(B + 8) == 4);
    }
}

// ---------------------------------------------------------------- lifter and runtime helpers

void test_lifter() {
    constexpr uint32_t B = 0x8C010000u;
    // mov.l L,r1 ; jsr @r1 ; nop ; bt.s 0x12 ; clrt ; mov #1,r0 ; bra 0x12 ; nop ; ... ; (12) rts ; nop ; (18) L
    const BootFile boot = program({
        /* 00 */ 0x4F22,  // sts.l pr,@-r15
        /* 02 */ 0xD105,  // mov.l 0x18,r1      (the address of the callee)
        /* 04 */ 0x410B,  // jsr @r1
        /* 06 */ 0x6143,  // mov r4,r1          (in the slot: after the target is read)
        /* 08 */ 0x8D03,  // bt.s 0x12
        /* 0a */ 0x0008,  // clrt               (in the slot: after the condition is read)
        /* 0c */ 0xE001,  // mov #1,r0
        /* 0e */ 0xA000,  // bra 0x12
        /* 10 */ 0x0009,  // nop
        /* 12 */ 0x4F26,  // lds.l @r15+,pr
        /* 14 */ 0x000B,  // rts
        /* 16 */ 0x6F56,  // mov.l @r5+,r15     (in the slot: after PR is read)
        /* 18 */ 0x001C, 0x8C01,
        /* 1c callee */ 0x000B,  // rts
        /* 1e */ 0x0009,
    });
    Cfg cfg(boot);
    cfg.run();
    CHECK(cfg.functions().size() == 2);
    const Lifter lifter(cfg);
    if (cfg.functions().contains(B)) {
        const LiftResult r = lifter.lift(cfg.functions().at(B));
        CHECK(r.ok);
        const std::string& code = r.code;
        CHECK(code.contains("void fn_8c010000(rt::Context& c) {"));
        // A push: the value stored, then the decrement.
        CHECK(code.contains("rt::st32(mem, r15 - 4, c.pr); r15 -= 4;"));
        // The literal is a constant; the call is direct, sets PR, runs the slot, and checks the return.
        CHECK(code.contains("r1 = 0x8c01001cu;"));
        CHECK(code.contains("{ c.pr = 0x8c010008u; r1 = r4; QILIN_OUT fn_8c01001c(c); "
                            "rt::returned_to(c, 0x8c010008u, 0x8c010004u); QILIN_IN }"));
        // bt.s: the condition from before the slot.
        CHECK(code.contains("{ const bool take = t; t = 0; if (take) goto L_8c010012; }"));
        CHECK(code.contains("goto L_8c010012;\nL_8c010012:\n"));
        // rts: PR from before the slot, which here pops into r15.
        CHECK(code.contains("{ const uint32_t ret = c.pr; QILIN_PC(0x8c010016u); r15 = rt::ld32(mem, r5); r5 += 4; "
                            "QILIN_OUT c.ret = ret; return; }"));
        // Registers written go back to the context; registers used are read again after a call.
        CHECK(code.contains("#define QILIN_OUT c.r[0] = r0; c.r[1] = r1; c.r[5] = r5; c.r[15] = r15; c.t = t;\n"));
        CHECK(code.contains("#define QILIN_IN r0 = c.r[0]; r1 = c.r[1]; r4 = c.r[4]; r5 = c.r[5]; r15 = c.r[15]; t = c.t;\n"));
        CHECK(!code.contains("    ;\n"));  // nops leave nothing behind
    }
    // With the callee as setjmp: resumable after the call (a longjmp back), the site armed with the
    // stack pointer setjmp sees, and the site's return in the result.
    if (cfg.functions().contains(B)) {
        const LiftResult r = Lifter(cfg, B + 0x1C).lift(cfg.functions().at(B));
        CHECK(r.ok);
        CHECK(r.jump_sites == std::vector<uint32_t>{B + 8});
        CHECK(r.code.contains("rt::JumpSite site_8c010008(0x8c010008u);"));
        CHECK(r.code.contains("{ c.pr = 0x8c010008u; r1 = r4; site_8c010008.arm(r15); QILIN_OUT fn_8c01001c(c); "));
        CHECK(r.code.contains("case 0x8c010008u: QILIN_IN goto L_8c010008;"));
        CHECK(r.code.contains("if (u.site == &site_8c010008) { resume = 0x8c010008u; continue; }"));
        CHECK(Lifter(cfg).lift(cfg.functions().at(B)).jump_sites.empty());
    }
    // A call through a pool word a mova points at (code may write it): the word is loaded at run
    // time, and the call is direct only while it still holds the function the analysis found.
    {
        const BootFile pool = program({
            /* 00 */ 0x4F22,  // sts.l pr,@-r15
            /* 02 */ 0xC703,  // mova 0x10,r0
            /* 04 */ 0xD102,  // mov.l 0x10,r1
            /* 06 */ 0x410B,  // jsr @r1
            /* 08 */ 0x0009,  // nop
            /* 0a */ 0x4F26,  // lds.l @r15+,pr
            /* 0c */ 0x000B,  // rts
            /* 0e */ 0x0009,  // nop
            /* 10 */ 0x0014, 0x8C01,
            /* 14 callee */ 0x000B, 0x0009,
        });
        Cfg pcfg(pool);
        pcfg.run();
        CHECK(pcfg.functions().contains(B));
        if (pcfg.functions().contains(B)) {
            const LiftResult r = Lifter(pcfg).lift(pcfg.functions().at(B));
            CHECK(r.ok && r.code.contains("r1 = rt::ld32(mem, 0x8c010010u);"));
            CHECK(r.code.contains("if (qilin::guest_code_address(target) == 0x8c010014u) { fn_8c010014(c); } "
                                  "else rt::call(c, target, 0x8c010006u);"));
        }
    }
    // A wait loop (KnownBuild::idle): its head waits for an interrupt instead of only polling; an
    // address that isn't a loop's head is refused.
    {
        const BootFile wait = program({
            /* 00 */ 0xE100,  // mov #0,r1
            /* 02 */ 0x6042,  // mov.l @r4,r0      (the loop's head)
            /* 04 */ 0x2008,  // tst r0,r0
            /* 06 */ 0x89FC,  // bt 0x02
            /* 08 */ 0x000B,  // rts
            /* 0a */ 0x0009,
        });
        Cfg wcfg(wait);
        wcfg.run();
        CHECK(wcfg.functions().contains(B));
        if (wcfg.functions().contains(B)) {
            const uint32_t head[] = {B + 2}, not_head[] = {B + 4};
            const LiftResult plain = Lifter(wcfg).lift(wcfg.functions().at(B));
            CHECK(plain.ok && plain.code.contains("QILIN_POLL_IRQ(") && !plain.code.contains("QILIN_IDLE("));
            const LiftResult idle = Lifter(wcfg, 0, head).lift(wcfg.functions().at(B));
            CHECK(idle.ok && idle.code.contains("L_8c010002:\n    QILIN_TICK(0x8c010002u);\n    QILIN_IDLE("));
            CHECK(!Lifter(wcfg, 0, not_head).lift(wcfg.functions().at(B)).ok);
        }
    }
    // A loop's head before the first instruction naming r15 still polls with r15's local: the code
    // after it moves r15 and branches back, so the context's r15 would be stale there.
    // mov #0,r1 ; (02) mov.l @r4,r0 ; add #-4,r15 ; tst r0,r0 ; bt 0x02 ; rts ; nop
    {
        const BootFile loop = program({0xE100, 0x6042, 0x7FFC, 0x2008, 0x89FB, 0x000B, 0x0009});
        Cfg lcfg(loop);
        lcfg.run();
        const LiftResult r = Lifter(lcfg).lift(lcfg.functions().at(B));
        CHECK(r.ok && r.code.contains("L_8c010002:\n    QILIN_TICK(0x8c010002u);\n    QILIN_POLL_IRQ(r15);\n"));
    }
    // The compiler's switch becomes a switch on the target, and a tail call a call and return.
    {
        const BootFile sw = program({0x0009, 0x0009, 0x6043, 0xE103, 0x3012, 0x890B, 0x4000, 0x6103, 0xC701, 0x001D, 0x0023, 0x0009,
                                     0x0006, 0x0008, 0x000C, 0xE001, 0x000B, 0x0009, 0xD301, 0x432B, 0x0009, 0x0000,
                                     0x0034, 0x8C01, 0x0000, 0x0000, 0x000B, 0x0009});
        Cfg c2(sw);
        c2.run();
        const LiftResult r = Lifter(c2).lift(c2.functions().at(B));
        CHECK(r.ok);
        CHECK(r.code.contains("{ const uint32_t target = 0x8c010018u + r0; switch (target) { "
                              "case 0x8c01001eu: goto L_8c01001e; case 0x8c010020u: goto L_8c010020; "
                              "case 0x8c010024u: goto L_8c010024; default: rt::bad_jump(0x8c010014u, target); } }"));
        CHECK(r.code.contains("QILIN_OUT fn_8c010034(c); return;"));
        CHECK(r.code.contains("if (t) goto L_8c010024;"));
    }
    // What the lifter refuses, with the reason.
    {
        const BootFile priv = program({0x001B, 0x000B, 0x0009});  // sleep
        Cfg c4(priv);
        c4.run();
        const LiftResult p = Lifter(c4).lift(c4.functions().at(B));
        CHECK(!p.ok && p.why == "privileged: sleep");
    }
    // A branch into a delay slot: bt to the slot of the bra below; the slot runs as part of the bra,
    // and under its own label as an ordinary instruction followed by the next.
    // bt 8c010006 ; nop ; bra 8c01000a ; add #1,r0 (slot) ; add #2,r0 ; rts ; nop
    {
        const BootFile into = program({0x8901, 0x0009, 0xA001, 0x7001, 0x7002, 0x000B, 0x0009});
        Cfg c7(into);
        c7.run();
        const LiftResult r = Lifter(c7).lift(c7.functions().at(B));
        CHECK(r.ok);
        CHECK(r.code.contains("if (t) goto L_8c010006;"));
        CHECK(r.code.contains("r0 += 0x00000001u; goto L_8c01000a;"));
        CHECK(r.code.contains("L_8c010006:\n    QILIN_TICK(0x8c010006u);\n    r0 += 0x00000001u;\n    r0 += 0x00000002u;\nL_8c01000a:"));
    }
    // A pool word the code also writes through a mova pointer (hand-written exception code keeps r0
    // there) is loaded from memory; an ordinary literal is a constant, and recorded as folded.
    // mova L,r0 ; mov.l r1,@r0 ; mov.l L,r2 ; rts ; nop ; nop ; L: .long 0x56781234
    {
        const BootFile pool = program({0xC702, 0x2012, 0xD201, 0x000B, 0x0009, 0x0009, 0x1234, 0x5678});
        Cfg c8(pool);
        c8.run();
        const LiftResult r = Lifter(c8).lift(c8.functions().at(B));
        CHECK(r.ok && r.code.contains("QILIN_PC(0x8c010004u); r2 = rt::ld32(mem, 0x8c01000cu);") && r.folded.empty());
        const BootFile plain = program({0xD201, 0x000B, 0x0009, 0x0009, 0x1234, 0x5678});  // mov.l L,r2 ; rts ; nop
        Cfg c9(plain);
        c9.run();
        const LiftResult q = Lifter(c9).lift(c9.functions().at(B));
        CHECK(q.ok && q.code.contains("r2 = 0x56781234u;") && q.folded.size() == 1 && q.folded[0].first == B + 8);
    }
    // A jump to the function's own code through its uncached alias (start-up does this to set up the
    // cache) is a branch inside the function:
    // mova L,r0 ; mov.l K,r1 ; or r0,r1 ; jmp @r1 ; nop ; K: .long 0xA0000000 ; L: add #1,r2 ; rts ; nop
    {
        const BootFile alias = program({0xC703, 0xD102, 0x210B, 0x412B, 0x0009, 0x0009, 0x0000, 0xA000,
                                        0x7201, 0x000B, 0x0009});
        Cfg c10(alias);
        c10.run();
        const Function& f = c10.functions().at(B);
        CHECK(f.jumps.size() == 1 && f.jumps.at(B + 6) == B + 0x10 && f.tails.empty());
        const LiftResult r = Lifter(c10).lift(f);
        CHECK(r.ok && r.code.contains("goto L_8c010010;") && r.code.contains("L_8c010010:"));
    }
    // Privileged state: the interrupt mask the libraries set, and rte.
    {
        // stc sr,r0 ; or #0xF0,r0 ; ldc r0,sr ; stc r1_bank,r2 ; rts ; nop
        const BootFile mask = program({0x0002, 0xCBF0, 0x400E, 0x0292, 0x000B, 0x0009});
        Cfg c5(mask);
        c5.run();
        const LiftResult m = Lifter(c5).lift(c5.functions().at(B));
        CHECK(m.ok);
        CHECK(m.code.contains("r0 = rt::get_sr(c, t);"));
        CHECK(m.code.contains("{ const uint32_t v = r0; QILIN_OUT rt::set_sr(c, v, 0x8c010004u); QILIN_IN }"));
        CHECK(m.code.contains("r2 = c.rbank[1];"));
        const BootFile rte = program({0x002B, 0x0009});  // rte ; nop
        Cfg c6(rte);
        c6.run();
        const LiftResult e = Lifter(c6).lift(c6.functions().at(B));
        CHECK(e.ok && e.code.contains("const uint32_t ret = c.spc; QILIN_OUT rt::set_sr(c, c.ssr, 0x8c010000u); QILIN_IN"));
        CHECK(e.code.contains("rt::exception_return(c, 0x8c010000u, ret)"));
    }

    // ---- the guest address space: main RAM at all sixteen of its addresses ----
    {
        rt::GuestMemory memory;
        CHECK(memory.ok());
        if (memory.ok()) {
            uint8_t* const g = memory.base();
            CHECK(memory.ram() == g + 0x8C000000u);
            const uint32_t word = 0x12345678u;
            std::memcpy(g + 0x8C010000u, &word, 4);  // cached
            // The compiler can't know two addresses are one byte: without a barrier it may read the
            // aliases before the write (GCC does on ARM64).
            std::atomic_signal_fence(std::memory_order_seq_cst);
            bool same = true;
            for (unsigned i = 0; i < rt::GuestMemory::kRamViews; ++i) {
                uint32_t v = 0;
                std::memcpy(&v, g + rt::GuestMemory::ram_view(i) + 0x10000u, 4);
                same = same && v == word;
            }
            CHECK(same);
            g[0xAD010004u] = 0xAB;  // through the uncached mirror
            std::atomic_signal_fence(std::memory_order_seq_cst);
            CHECK(g[0x8C010004u] == 0xAB && g[0x0F010004u] == 0xAB);
            CHECK(rt::GuestMemory::ram_view(0) == 0x0C000000u && rt::GuestMemory::ram_view(15) == 0xCF000000u);
            // Through the access helpers, constant addresses in different views need no barrier: they
            // are folded to one view when compiled.
            uint8_t* const saved = rt::g_mem;
            rt::g_mem = g;
            rt::st32(0x8C020000u, 0x11111111u);
            rt::st32(0xAC020000u, 0x22222222u);
            const uint32_t through_mirror = rt::ld32(0x0F020000u);
            rt::st8(0xAD020001u, 0x33);
            const uint32_t cached = rt::ld32(0x8C020000u);
            rt::g_mem = saved;
            CHECK(through_mirror == 0x22222222u && cached == 0x22223322u);
            CHECK(rt::view(0x8C020000u) == 0x8C020000u);
        }
    }

    // ---- fibers: two stacks passing control back and forth, with an exception on one ----
    {
        struct Ping {
            rt::Fiber* main = nullptr;
            rt::Fiber* other = nullptr;
            std::vector<int> log;
        } ping;
        ping.main = &rt::Fiber::current();
        rt::Fiber other(
            [](void* p) {
                auto* state = static_cast<Ping*>(p);
                for (int i = 0;; ++i) {
                    try {
                        if (i == 1) throw i;  // caught on this fiber's own stack
                        state->log.push_back(10 + i);
                    } catch (int k) {
                        state->log.push_back(100 + k);
                    }
                    state->main->switch_to();
                }
            },
            &ping, 64u << 10);
        ping.other = &other;
        CHECK(other.ok());
        for (int i = 0; i < 3; ++i) {
            ping.log.push_back(i);
            other.switch_to();
        }
        CHECK((ping.log == std::vector<int>{0, 10, 1, 101, 2, 12}));
        CHECK(&rt::Fiber::current() == ping.main);
    }

    // ---- the helpers generated code calls ----
    // FPSCR.RM: 1 + 0.75 ulp rounds up to nearest, down toward zero; RM 2 is reserved and stops.
    {
        // Operands from memory, as in lifted code (constants could be folded at compile time).
        volatile uint32_t one = 0x3F800000u, part = 0x33C00000u;
        uint32_t fpscr = 0x00040000u;
        CHECK(rt::fadd(one, part) == 0x3F800001u);
        rt::lds_fpscr(fpscr, 0x00040001u, 0);
        CHECK(fpscr == 0x00040001u && rt::fadd(one, part) == 0x3F800000u);
        CHECK(rt::fmul(one, part) == 0x33C00000u && rt::fdiv(one, 0x40400000u) == 0x3EAAAAAAu);  // 1/3 truncated
        rt::lds_fpscr(fpscr, 0x00040000u, 0);
        CHECK(rt::fadd(one, part) == 0x3F800001u && rt::fdiv(one, 0x40400000u) == 0x3EAAAAABu);
        bool stopped = false;
        try {
            rt::lds_fpscr(fpscr, 0x00040002u, 0x8c010000u);
        } catch (const rt::Stop& stop) {
            stopped = stop.kind == rt::Stop::Unsupported;
        }
        CHECK(stopped && fpscr == 0x00040000u);
    }
    {
        rt::Context c;
        c.t = 1, c.q = 1;
        CHECK(rt::get_sr(c, c.t) == 0x400001F1u);
        for (uint32_t i = 0; i < 8; ++i) c.r[i] = i, c.rbank[i] = 100 + i;
        rt::set_sr(c, 0x600000F2u, 0);  // RB = 1: the banks swap; T, S, Q, M from the value
        CHECK(c.r[3] == 103 && c.rbank[3] == 3 && c.t == 0 && c.s == 1 && c.q == 0 && c.sr == 0x600000F0u);
        rt::set_sr(c, 0x400000F0u, 0);
        CHECK(c.r[3] == 3 && c.rbank[3] == 103);
        bool stopped = false;
        try {
            rt::set_sr(c, 0x000000F0u, 0x8c010000u);  // user mode
        } catch (const rt::Stop& stop) {
            stopped = stop.kind == rt::Stop::Unsupported && stop.value == 0xF0u;
        }
        CHECK(stopped);
    }
    uint32_t t = 1;
    CHECK(rt::addc(0xFFFFFFFFu, 0, t) == 0 && t == 1);
    CHECK(rt::addc(1, 2, t) == 4 && t == 0);
    CHECK(rt::subc(0, 0, t) == 0 && t == 0);
    t = 1;
    CHECK(rt::subc(0, 0, t) == 0xFFFFFFFFu && t == 1);
    CHECK(rt::subc(5, 3, t) == 1 && t == 0);
    CHECK(rt::addv(0x7FFFFFFFu, 1, t) == 0x80000000u && t == 1);
    CHECK(rt::addv(1, 1, t) == 2 && t == 0);
    CHECK(rt::subv(0x80000000u, 1, t) == 0x7FFFFFFFu && t == 1);
    CHECK(rt::subv(3, 5, t) == 0xFFFFFFFEu && t == 0);
    CHECK(rt::cmp_str(0x11223344u, 0x55663377u) == 1 && rt::cmp_str(0x11223344u, 0x44332211u) == 0);
    CHECK(rt::shad(0x80000000u, 0xFFFFFFFFu) == 0xC0000000u);   // right by 1, arithmetic
    CHECK(rt::shad(0x80000000u, 0xFFFFFFE0u) == 0xFFFFFFFFu);   // right by 32: all sign
    CHECK(rt::shad(1, 4) == 16 && rt::shad(1, 36) == 16);       // left by the low five bits
    CHECK(rt::shld(0x80000000u, 0xFFFFFFFFu) == 0x40000000u);
    CHECK(rt::shld(0x80000000u, 0xFFFFFFE0u) == 0);
    // div1: the manual's 32 / 16 unsigned division (shll16 ; div0u ; 16 x div1 ; rotcl ; extu.w).
    const auto divide = [](uint32_t dividend, uint32_t divisor) {
        rt::Context c;
        uint32_t tt = 0, rn = dividend;
        const uint32_t rm = divisor << 16;
        for (int i = 0; i < 16; ++i) rn = rt::div1(c, rn, rm, tt);
        return (rn << 1 | tt) & 0xFFFFu;
    };
    CHECK(divide(1000, 7) == 142 && divide(0, 5) == 0 && divide(65535, 1) == 65535 && divide(0x12345678u, 0x4321u) == 0x12345678u / 0x4321u);
    // mac.l saturates to 48 bits when S is set; mac.w saturates MACL.
    {
        rt::Context c;
        c.mach = 0x00007FFFu, c.macl = 0xFFFFFFFFu;
        rt::mac_l(c, 2, 3);
        CHECK(c.mach == 0x00008000u && c.macl == 5);
        c.mach = 0x00007FFFu, c.macl = 0xFFFFFFFFu, c.s = 1;
        rt::mac_l(c, 2, 3);
        CHECK(c.mach == 0x00007FFFu && c.macl == 0xFFFFFFFFu);
        c = {};
        c.s = 1, c.mach = 0x12345678u, c.macl = 0x7FFFFFFFu;
        rt::mac_w(c, 2, 3);
        CHECK(c.macl == 0x7FFFFFFFu && c.mach == 1);
        c.mach = 0xABCDEF12u, c.macl = 0x80000000u;
        rt::mac_w(c, 0xFFFFu, 1);
        CHECK(c.macl == 0x80000000u && c.mach == 1);
        c.mach = 0xABCDEF12u;
        rt::mac_w(c, 1, 1);
        CHECK(c.macl == 0x80000001u && c.mach == 0xABCDEF12u);
        // The values measured on the SH7091 (docs in guest.hpp): saturated, MACH becomes 1;
        // in range, MACH is kept, and without S the sum carries into it.
        c.mach = 0xABCDEF12u, c.macl = 0x7FFFFFFAu;
        rt::mac_w(c, 2, 3);
        CHECK(c.mach == 1 && c.macl == 0x7FFFFFFFu);
        c.mach = 0x0000000Fu, c.macl = 0xFFFFFFFFu;
        rt::mac_w(c, 0x7FFFu, 0x7FFFu);
        CHECK(c.mach == 0x0000000Fu && c.macl == 0x3FFF0000u);
        c.s = 0, c.mach = 0xABCDEF12u, c.macl = 0x7FFFFFFAu;
        rt::mac_w(c, 2, 3);
        CHECK(c.mach == 0xABCDEF12u && c.macl == 0x80000000u);
        c.s = 1;
        c = {};
        c.macl = 0xFFFFFFFFu;
        rt::mac_w(c, 0xFFFFu, 1);  // -1 * 1 added to 0x00000000_FFFFFFFF
        CHECK(c.macl == 0xFFFFFFFEu && c.mach == 0);
    }
}

// ---------------------------------------------------------------- floating point

void test_floating_point() {
    using namespace qilin::rt;
    const auto bits = [](float f) { return std::bit_cast<uint32_t>(f); };
    // DN = 1: denormalised inputs are zero, and so are denormalised results.
    CHECK(fadd(0x00800000u, 0x00000001u) == 0x00800000u);
    CHECK(fadd(0x80000001u, 0x00000000u) == 0x00000000u);  // -0 + +0
    CHECK(fsub(0x00800001u, 0x00800000u) == 0);            // 2^-149: denormal
    CHECK(fmul(0x00000001u, bits(1073741824.0f)) == 0);   // denormal * 2^30: the input is zero
    CHECK(fcmp_eq(0x00000001u, 0x80000000u) == 1);          // a denormal equals zero
    // Any NaN result is the default NaN.
    CHECK(fadd(0x7F800000u, 0xFF800000u) == kDefaultNan);
    CHECK(fadd(0x7FC12345u, bits(1.0f)) == kDefaultNan);
    CHECK(fsqrt(bits(-1.0f)) == kDefaultNan);
    CHECK(fsqrt(0x00000001u) == 0u && fsqrt(0x80000001u) == 0x80000000u);
    CHECK(dsqrt(0x0000000000000001ull) == 0ull && dsqrt(0x8000000000000001ull) == 0x8000000000000000ull);
    CHECK(fsrra(0x00000001u) == 0x7F800000u && fsrra(0x80000001u) == 0xFF800000u);
    CHECK(fdiv(bits(1.0f), 0) == 0x7F800000u);
    CHECK(dadd(0x7FF0000000000000ull, 0xFFF0000000000000ull) == kDefaultNan64);
    CHECK(fcmp_gt(0x7FC00000u, bits(1.0f)) == 0);
    // fmac rounds once: (1 + 2^-23)^2 - (1 + 2^-22) = 2^-46.
    CHECK(fmac(0x3F800001u, 0x3F800001u, 0xBF800002u) == 0x28800000u);
    // Conversions.
    CHECK(float_s(0x7FFFFFFFu) == 0x4F000000u);
    CHECK(ftrc_s(bits(-2.7f)) == 0xFFFFFFFEu && ftrc_s(bits(3e9f)) == 0x7FFFFFFFu);
    CHECK(ftrc_s(bits(-3e9f)) == 0x80000000u);
    CHECK(ftrc_s(0x7FC00000u) == 0x80000000u && ftrc_s(0xFFC00000u) == 0x80000000u);
    CHECK(ftrc_s(0x7F800000u) == 0x7FFFFFFFu && ftrc_s(0xFF800000u) == 0x80000000u);
    CHECK(ftrc_d(0x7FF8000000000000ull) == 0x80000000u && ftrc_d(0xFFF8000000000000ull) == 0x80000000u);
    CHECK(ftrc_d(b64(2147483647.75)) == 0x7FFFFFFFu && ftrc_d(b64(2147483648.0)) == 0x7FFFFFFFu);
    CHECK(ftrc_d(b64(-2147483647.75)) == 0x80000001u && ftrc_d(b64(-2147483648.75)) == 0x80000000u);
    CHECK(ftrc_d(b64(-2147483649.0)) == 0x80000000u);
    CHECK(fcnvds(std::bit_cast<uint64_t>(1.0 / 3.0)) == 0x3EAAAAABu);
    // A per-picture step (KnownBuild::frame_steps): trunc as ftrc at the game's rate; drawn twice as
    // often, trunc(2x) shared out, 16 then 17 for the race clock's 1000 / 60 (the game's 33); at
    // 144 a second, 33 for every 4.8 pictures.
    g_frame_share = 1.0;
    CHECK(frame_step(0, bits(1000.0f / 30.0f)) == 33u && frame_step(0, bits(-2.7f)) == 0xFFFFFFFEu);
    g_frame_share = 0.5;
    {
        const uint32_t ms = bits(1000.0f / 60.0f);
        const uint32_t a = frame_step(1, ms), b = frame_step(1, ms), c = frame_step(1, ms), d = frame_step(1, ms);
        CHECK(a == 16u && b == 17u && c == 16u && d == 17u);
        CHECK(frame_step(2, ms) == 16u);  // each step its own turn
        CHECK(frame_step(3, bits(-1000.0f / 60.0f)) + frame_step(3, bits(-1000.0f / 60.0f)) == static_cast<uint32_t>(-33));
    }
    g_frame_share = 30.0 / 144.0;
    {
        uint32_t sum = 0;
        for (int i = 0; i < 24; ++i) sum += frame_step(4, bits(1000.0f / 144.0f));  // 24 pictures: 5 of the game's
        CHECK(sum == 165u);
    }
    // Render at a nominal 60 Hz but advance the race in uneven slices.
    reset_frame_steps();
    g_frame_share = 0.5;
    const uint32_t lap_ms = bits(1000.0f / 60.0f);
    g_frame_elapsed_share = 0.25;
    CHECK(frame_step(1, lap_ms) == 8);
    g_frame_elapsed_share = 0.0;
    CHECK(frame_step(1, lap_ms) == 0);
    g_frame_elapsed_share = 0.75;
    CHECK(frame_step(1, lap_ms) == 25);
    g_frame_elapsed_share = 1.0;
    CHECK(frame_step(1, lap_ms) == 33);
    g_frame_elapsed_share = 0.02;
    CHECK(frame_step(1, lap_ms) == 0);
    reset_frame_steps();
    g_frame_elapsed_share = 0.02;
    CHECK(frame_step(1, lap_ms) == 0);  // a new race does not inherit an old fraction
    reset_frame_steps();
    g_frame_share = 1.0;
    CHECK(fcnvsd(bits(0.5f)) == std::bit_cast<uint64_t>(0.5));
    CHECK(float_d(0x80000000u) == std::bit_cast<uint64_t>(-2147483648.0));
    // Double registers: DRn is FRn (high) and FRn+1.
    uint32_t bank[16] = {};
    set64(bank, 2, std::bit_cast<uint64_t>(1.5));
    CHECK(bank[2] == 0x3FF80000u && bank[3] == 0 && get64(bank, 2) == std::bit_cast<uint64_t>(1.5));
    // A 64-bit fmov puts the even register at the lower address (the hardware's order).
    {
        // 64 bytes standing for RAM at 0x8C000000 (the access helpers take RAM's addresses only).
        std::vector<uint8_t> memory(64, 0);
        uint8_t* const saved = g_mem;
        g_mem = memory.data() - 0x8C000000u;
        bank[4] = 0x11111111u, bank[5] = 0x22222222u;
        st_pair(0x8C000008u, bank, 4);
        CHECK(ld32(0x8C000008u) == 0x11111111u && ld32(0x8C00000Cu) == 0x22222222u);
        // The compiler's double constants are laid out that way: 0.301 as 3FD34395 810624DD.
        st32(0x8C000010u, 0x3FD34395u), st32(0x8C000014u, 0x810624DDu);
        ld_pair(0x8C000010u, bank, 6);
        CHECK(f64(get64(bank, 6)) == 0.301);
        g_mem = saved;
    }
    // fipr, ftrv, fsrra, fsca.
    for (unsigned i = 0; i < 8; ++i) bank[i] = bits(float(i + 1));
    CHECK(fipr(bank, 0, 4) == bits(70.0f));
    uint32_t matrix[16] = {};
    for (unsigned i = 0; i < 4; ++i) matrix[5 * i] = bits(1.0f);
    ftrv(matrix, bank, 4);
    CHECK(bank[4] == bits(5.0f) && bank[7] == bits(8.0f));
    // The four products are summed in double and rounded once (Toy Commander's model, measured against
    // Flycast), not rounded to single after each multiply and add: 1 + 2^-24 + 2^-24 is the next single
    // after 1 (in single steps each addend is a tie, rounded back to 1), and 2^30 + 1 - 2^30 is 1 (not 0).
    {
        uint32_t v[8] = {bits(1.0f), bits(0x1p-24f), bits(0x1p-24f), 0, bits(1.0f), bits(1.0f), bits(1.0f), 0};
        CHECK(fipr(v, 0, 4) == 0x3F800001u);
        v[0] = bits(0x1p30f), v[1] = bits(1.0f), v[2] = bits(-0x1p30f);
        CHECK(fipr(v, 0, 4) == bits(1.0f));
        // A denormal operand is zero (DN = 1), a NaN gives the default NaN, and ftrv's elements are fipr's.
        v[0] = 0x00000001u, v[1] = 0, v[2] = 0;
        CHECK(fipr(v, 0, 4) == 0);
        v[0] = 0x7FC12345u;
        CHECK(fipr(v, 0, 4) == kDefaultNan);
        uint32_t m[16] = {}, w[4] = {bits(1.0f), bits(1.0f), bits(1.0f), 0};
        m[1] = bits(0x1p30f), m[5] = bits(1.0f), m[9] = bits(-0x1p30f);  // row 1
        m[0] = bits(2.0f), m[10] = bits(3.0f), m[15] = bits(1.0f);        // rows 0, 2 and 3
        ftrv(m, w, 0);
        CHECK(w[0] == bits(2.0f) && w[1] == bits(1.0f) && w[2] == bits(3.0f) && w[3] == 0);
        // Rows that differ, so a transposed matrix gives other results (Toy Commander's lift_run
        // case): row r is (r+1, 10(r+1), 100(r+1), 1000(r+1)), stored column-major.
        for (unsigned r = 0; r < 4; ++r)
            for (unsigned col = 0; col < 4; ++col) m[r + 4 * col] = bits(float((r + 1) * (col == 0 ? 1 : col == 1 ? 10 : col == 2 ? 100 : 1000)));
        uint32_t x[4] = {bits(1.0f), bits(2.0f), bits(3.0f), bits(4.0f)};
        ftrv(m, x, 0);
        for (unsigned r = 0; r < 4; ++r) CHECK(x[r] == bits(float(4321 * (r + 1))));
    }
    // ftrv four rows at a time (SSE2, NEON) gives ftrv_scalar's bits: random operands of every
    // size, sign and kind (zeros, denormals, infinities, NaNs, terms that cancel), rounded to
    // nearest and toward zero (the game's FPSCR.RM = 1).
    {
        uint64_t state = 0x9E3779B97F4A7C15ull;
        const auto next = [&] {
            state ^= state << 13, state ^= state >> 7, state ^= state << 17;
            return state;
        };
        const auto operand = [&]() -> uint32_t {
            const uint64_t r = next();
            const auto high = static_cast<uint32_t>(r >> 32);
            switch (r % 16) {
            case 0: return 0;
            case 1: return 0x80000000u;
            case 2: return high & 0x807FFFFFu;                       // a denormal (or zero)
            case 3: return 0x7F800000u | (high & 0x80000000u);       // an infinity
            case 4: return 0x7F800001u | (high & 0x807FFFFFu);       // a NaN
            case 5: return bits(static_cast<float>(static_cast<int>(high % 128) - 64));  // small integers
            case 6: return (high & 0x80000000u) | ((0x70u + static_cast<uint32_t>(r >> 8) % 32u) << 23) | (static_cast<uint32_t>(r >> 16) & 0x7FFFFFu);
            default: return high;
            }
        };
        unsigned differences = 0;
        for (const int mode : {FE_TONEAREST, FE_TOWARDZERO}) {
            std::fesetround(mode);
            for (int trial = 0; trial < 200000; ++trial) {
                uint32_t matrix_bits[16], fast[8], slow[8];
                for (uint32_t& m : matrix_bits) m = operand();
                for (unsigned k = 0; k < 8; ++k) fast[k] = slow[k] = operand();
                // Now and then a row whose first and third terms cancel.
                if (trial % 7 == 0) matrix_bits[8] = matrix_bits[0] ^ 0x80000000u, fast[6] = slow[6] = slow[4];
                ftrv(matrix_bits, fast, 4);
                ftrv_scalar(matrix_bits, slow, 4);
                if (std::memcmp(fast, slow, sizeof fast) != 0) ++differences;
            }
        }
        std::fesetround(FE_TONEAREST);
        CHECK(differences == 0);
    }
    CHECK(fsrra(bits(4.0f)) == bits(0.5f));
    fsca(0, bank, 0);
    CHECK(bank[0] == 0 && bank[1] == bits(1.0f));
    fsca(0x4000, bank, 0);  // a quarter turn
    CHECK(bank[0] == bits(1.0f) && bank[1] == 0);
    fsca(0x2000, bank, 0);  // an eighth
    CHECK(bank[0] == 0x3F3504F3u && bank[1] == 0x3F3504F3u);
    fsca(0x1C000, bank, 0);  // three quarters (bits above 16 ignored)
    CHECK(bank[0] == bits(-1.0f) && bank[1] == 0);
    // Every angle, from the table or worked out, in both rounding modes.
    for (const int mode : {FE_TONEAREST, FE_TOWARDZERO}) {
        std::fesetround(mode);
        unsigned differ = 0;
        for (uint32_t angle = 0; angle < 0x10000u; ++angle) {
            uint32_t a[2], b[2];
            fsca(angle, a, 0), fsca_worked_out(angle, b, 0);
            differ += a[0] != b[0] || a[1] != b[1];
        }
        std::fesetround(FE_TONEAREST);
        CHECK(differ == 0);
    }
    // Loading FPSCR: no exception enables (round to zero is tested with the helpers).
    uint32_t fpscr = 0;
    lds_fpscr(fpscr, 0x00040000u, 0);
    CHECK(fpscr == 0x00040000u);
    bool stopped = false;
    try {
        lds_fpscr(fpscr, 0x00040C00u, 0x8C010000u);  // invalid-operation and division-by-zero enables
    } catch (const Stop& stop) {
        stopped = stop.kind == Stop::Unsupported && stop.value == 0x00040C00u;
    }
    CHECK(stopped && fpscr == 0x00040000u);
}

void test_lifter_floating_point() {
    const auto lift = [](std::initializer_list<unsigned> words, bool variable_fp_bank = false) {
        const BootFile image = program(words);
        Cfg cfg(image);
        cfg.run();
        return Lifter(cfg, 0, {}, {}, variable_fp_bank).lift(cfg.functions().at(0x8C010000u));
    };
    // Single precision in the entry mode.
    const LiftResult single = lift({0xF210, 0xF225, 0x000B, 0x0009});  // fadd fr1,fr2 ; fcmp/gt fr2,fr2 ; rts ; nop
    CHECK(single.ok && single.code.contains("c.fr[0][2] = rt::fadd(c.fr[0][2], c.fr[0][1]);"));
    CHECK(single.code.contains("t = rt::fcmp_gt(c.fr[0][2], c.fr[0][2]);"));
    // A register compared with itself is written as its known result (Clang refuses r1 == r1 under -Werror).
    const LiftResult same = lift({0x3110, 0x3227, 0x3212, 0x000B, 0x0009});  // cmp/eq r1,r1 ; cmp/gt r2,r2 ; cmp/hs r1,r2 ; rts ; nop
    CHECK(same.ok && same.code.contains("t = 1u; /* cmp/eq of a register with itself */") &&
          same.code.contains("t = 0u; /* cmp/gt of a register with itself */") && !same.code.contains("cmp/hs of a register"));
    // ... also in a delay slot, written inline before the return: no line comment may cut it off.
    const LiftResult slot = lift({0x000B, 0x3110});  // rts ; cmp/eq r1,r1
    CHECK(slot.ok && slot.code.contains("t = 1u; /* cmp/eq of a register with itself */") &&
          std::ranges::all_of(std::views::split(slot.code, '\n'), [](auto line) {
              const std::string_view l(line.begin(), line.end());
              return !l.contains("of a register with itself") || !l.contains("//");
          }));
    // The compiler's change to double precision and back.
    const LiftResult dbl = lift({0x006A, 0xD105, 0x201B, 0x406A, 0xF420, 0x006A, 0xD103, 0x2019, 0x406A, 0xF210,
                                 0x000B, 0x0009, 0x0000, 0x0008, 0xFFFF, 0xFFF7});
    CHECK(dbl.ok);
    CHECK(dbl.code.contains("rt::set64(c.fr[0], 4, rt::dadd(rt::get64(c.fr[0], 4), rt::get64(c.fr[0], 2)));"));
    CHECK(dbl.code.contains("rt::lds_fpscr(c.fpscr, r0, 0x8c010006u);"));
    CHECK(dbl.code.contains("c.fr[0][2] = rt::fadd(c.fr[0][2], c.fr[0][1]);"));
    // fschg: 64-bit moves, DR for an even register and XD for an odd one.
    // fschg ; fmov dr2,xd4 ; fmov @r4,dr6 ; fmov xd2,@-r15 ; fschg ; rts ; nop
    const LiftResult pairs = lift({0xF3FD, 0xF52C, 0xF648, 0xFF3B, 0xF3FD, 0x000B, 0x0009});
    CHECK(pairs.ok);
    CHECK(pairs.code.contains("c.fpscr ^= rt::kFpscrSz;"));
    CHECK(pairs.code.contains("{ const uint32_t hi = c.fr[0][2], lo = c.fr[0][3]; c.fr[1][4] = hi; c.fr[1][5] = lo; }"));
    CHECK(pairs.code.contains("rt::ld_pair(r4, c.fr[0], 6);"));
    CHECK(pairs.code.contains("rt::st_pair(r15 - 8, c.fr[1], 2); r15 -= 8;"));
    // frchg: the banks swap. frchg ; fmov fr1,fr0 ; frchg ; rts ; nop
    const LiftResult banks = lift({0xFBFD, 0xF01C, 0xFBFD, 0x000B, 0x0009});
    CHECK(banks.ok && banks.code.contains("c.fr[1][0] = c.fr[1][1];") && banks.code.contains("c.fpscr ^= rt::kFpscrFr;"));
    const LiftResult runtime_banks = lift({0xF3FD, 0xF52C, 0xF3FD, 0x000B, 0x0009}, true);
    CHECK(runtime_banks.ok && runtime_banks.code.contains("c.fr[c.fpscr >> 21 & 1u][2]") &&
          runtime_banks.code.contains("c.fr[1u ^ (c.fpscr >> 21 & 1u)][4]"));
    rt::g_fp_call_mask = 3;
    rt::expect_fp_mode(rt::kFpscrFr, 0, 0x8C010002u);
    bool size_stopped = false;
    try {
        rt::expect_fp_mode(rt::kFpscrFr | rt::kFpscrSz, 0, 0x8C010002u);
    } catch (const rt::Stop& stop) {
        size_stopped = stop.kind == rt::Stop::Unsupported;
    }
    rt::g_fp_call_mask = 7;
    CHECK(size_stopped);
    // fipr, ftrv, fsca, fmac.
    const LiftResult vector = lift({0xF4ED, 0xF9FD, 0xF2FD, 0xF21E, 0x000B, 0x0009});
    CHECK(vector.ok);
    CHECK(vector.code.contains("c.fr[0][7] = rt::fipr(c.fr[0], 0, 4);"));
    CHECK(vector.code.contains("rt::ftrv(c.fr[1], c.fr[0], 8);"));
    CHECK(vector.code.contains("rt::fsca(c.fpul, c.fr[0], 2);"));
    CHECK(vector.code.contains("c.fr[0][2] = rt::fmac(c.fr[0][0], c.fr[0][1], c.fr[0][2]);"));
    // A mode the analysis can't prove: the mode is read at run time. lds r4,fpscr ; fadd fr1,fr2 ; rts ; nop
    const LiftResult unknown = lift({0x446A, 0xF210, 0x000B, 0x0009});
    CHECK(unknown.ok);
    CHECK(unknown.code.contains("switch (c.fpscr >> 19 & 5u) { case 0u: { c.fr[0][2] = rt::fadd(c.fr[0][2], c.fr[0][1]); } break; "));
    CHECK(unknown.code.contains("case 5u: { "));  // double precision, bank 1
    CHECK(unknown.dynamic && !unknown.keeps_mode);
    // Defined in one precision only: the other's case stops, not the single-precision code run
    // for PR = 1. lds r4,fpscr ; fmac fr0,fr1,fr2 ; fcnvsd fpul,dr2 ; rts ; nop
    // mov r4,r4 ; rts ; nop: nothing, not a self-assignment (Clang's -Wself-assign under -Werror).
    const LiftResult self_move = lift({0x6443, 0x000B, 0x0009});
    CHECK(self_move.ok && self_move.code.contains("; /* mov of a register to itself */") && !self_move.code.contains("r4 = r4;"));
    const LiftResult one_precision = lift({0x446A, 0xF21E, 0xF2AD, 0x000B, 0x0009});
    CHECK(one_precision.ok && one_precision.dynamic);
    CHECK(one_precision.code.contains("case 0u: { c.fr[0][2] = rt::fmac(c.fr[0][0], c.fr[0][1], c.fr[0][2]); } break; case 1u: { rt::fp_mode_stop("));
    CHECK(one_precision.code.contains("case 0u: { rt::fp_mode_stop(") && one_precision.code.contains("rt::fcnvsd(c.fpul)"));
    // Returning in another mode is no longer a refusal: fschg ; rts ; nop is lifted as it is, and
    // marked for indirect callers to check.
    const LiftResult leak = lift({0xF3FD, 0x000B, 0x0009});
    CHECK(leak.ok && !leak.dynamic && !leak.keeps_mode && !leak.code.contains("expect_fp_mode"));
    {
        bool stopped = false;
        try {
            rt::expect_fp_mode(rt::kFpscrSz, 0, 0x8c010002u);
        } catch (const rt::Stop& stop) {
            stopped = stop.kind == rt::Stop::Unsupported;
        }
        CHECK(stopped);
        rt::expect_fp_mode(rt::kFpscrSz | 0x40000u, 2, 0);  // SZ alone is mode 2: no stop
    }
}

// ---------------------------------------------------------------- GD-ROM

// A synthetic GD-ROM's high-density area, as 2048-byte sectors from sector
// 45000: IP.BIN, an ISO 9660 file system with a directory and three files.
// The boot file sits in a second data track after an audio track, as on
// discs with CD audio.
struct SyntheticDisc {
    static constexpr uint32_t kTrack3Sectors = 40;   // 45000-45039
    static constexpr uint32_t kTrack4Sectors = 10;   // 45040-45049, audio
    static constexpr uint32_t kTrack5Sectors = 20;   // 45050-45069
    static constexpr uint32_t kRoot = 45020, kSub = 45021, kReadme = 45022, kDeep = 45023, kBoot = 45055;

    std::vector<uint8_t> boot = pattern(5000);       // spans three sectors
    std::vector<uint8_t> readme = {'h', 'e', 'l', 'l', 'o'};
    std::vector<uint8_t> deep = pattern(2048);
    std::vector<uint8_t> area = std::vector<uint8_t>(size_t(70) * 2048, 0);

    uint8_t* at(uint32_t sector) { return area.data() + size_t(sector - 45000) * 2048; }
    const uint8_t* at(uint32_t sector) const { return area.data() + size_t(sector - 45000) * 2048; }

    static void both32(uint8_t* p, uint32_t v) {
        for (int i = 0; i < 4; ++i) p[i] = p[7 - i] = static_cast<uint8_t>(v >> (8 * i));
    }

    // Appends a directory record at `p`; returns its length.
    static size_t record(uint8_t* p, std::string_view name, uint32_t sector, uint32_t size, bool directory) {
        const size_t length = (33 + name.size() + 1) & ~size_t(1);
        p[0] = static_cast<uint8_t>(length);
        both32(p + 2, sector);
        both32(p + 10, size);
        p[25] = directory ? 2 : 0;
        p[32] = static_cast<uint8_t>(name.size());
        std::memcpy(p + 33, name.data(), name.size());
        return length;
    }

    SyntheticDisc() {
        const std::vector<uint8_t> ip = synthetic_ip_bin();
        std::memcpy(at(45000), ip.data(), ip.size());
        uint8_t* pvd = at(45016);
        pvd[0] = 1;
        std::memcpy(pvd + 1, "CD001", 5);
        pvd[6] = 1;
        pvd[129] = pvd[130] = 8;   // logical block size 2048 in both byte orders
        record(pvd + 156, std::string_view("\0", 1), kRoot, 2048, true);

        uint8_t* root = at(kRoot);
        size_t pos = record(root, std::string_view("\0", 1), kRoot, 2048, true);
        pos += record(root + pos, std::string_view("\1", 1), kRoot, 2048, true);
        pos += record(root + pos, "1ST_READ.BIN;1", kBoot, static_cast<uint32_t>(boot.size()), false);
        pos += record(root + pos, "README.;1", kReadme, static_cast<uint32_t>(readme.size()), false);
        record(root + pos, "DATA", kSub, 2048, true);

        uint8_t* sub = at(kSub);
        pos = record(sub, std::string_view("\0", 1), kSub, 2048, true);
        pos += record(sub + pos, std::string_view("\1", 1), kRoot, 2048, true);
        record(sub + pos, "DEEP.DAT;1", kDeep, static_cast<uint32_t>(deep.size()), false);

        std::memcpy(at(kReadme), readme.data(), readme.size());
        std::memcpy(at(kDeep), deep.data(), deep.size());
        std::memcpy(at(kBoot), boot.data(), boot.size());
    }
};

uint8_t to_bcd(uint32_t v) { return static_cast<uint8_t>((v / 10) << 4 | v % 10); }

// `sectors` sectors of user data starting at `first`, as a raw Mode 1 track.
std::vector<uint8_t> raw_track(const uint8_t* data, uint32_t first, uint32_t sectors) {
    std::vector<uint8_t> raw(size_t(sectors) * 2352, 0);
    for (uint32_t i = 0; i < sectors; ++i) {
        uint8_t* s = raw.data() + size_t(i) * 2352;
        std::memset(s + 1, 0xFF, 10);
        const uint32_t address = first + i + 150;
        s[12] = to_bcd(address / 75 / 60), s[13] = to_bcd(address / 75 % 60), s[14] = to_bcd(address % 75);
        s[15] = 1;
        if (data) std::memcpy(s + 16, data + size_t(i) * 2048, 2048);
    }
    return raw;
}

void write_file(const std::filesystem::path& p, std::span<const uint8_t> bytes) {
    std::ofstream f(p, std::ios::binary);
    f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    CHECK(f.good());
}

void write_file(const std::filesystem::path& p, std::string_view text) {
    write_file(p, std::span(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
}

// A small uncompressed v5 GD-ROM CHD. Each physical hunk carries four
// CD frames (sector plus subcode) and the map points at its whole-file index.
void write_synthetic_chd(const std::filesystem::path& path, const SyntheticDisc& disc, bool corrupt) {
    constexpr uint32_t unit = 2448, frames_per_hunk = 4, hunk = unit * frames_per_hunk;
    constexpr size_t header_bytes = 124, metadata_start = 512;
    const uint32_t frames[] = {4, 6, SyntheticDisc::kTrack3Sectors, SyntheticDisc::kTrack4Sectors, SyntheticDisc::kTrack5Sectors};
    const uint32_t sizes[] = {2352, 2352, 2352, 2352, 2048};
    const char* types[] = {"MODE1_RAW", "AUDIO", "MODE1_RAW", "AUDIO", "MODE1"};
    std::array<std::vector<uint8_t>, 5> tracks{
        raw_track(nullptr, 0, frames[0]),
        std::vector<uint8_t>(size_t{frames[1]} * sizes[1], 0x11),
        raw_track(disc.at(45000), 45000, frames[2]),
        std::vector<uint8_t>(size_t{frames[3]} * sizes[3], 0x22),
        std::vector<uint8_t>(disc.at(45050), disc.at(45050) + size_t{frames[4]} * sizes[4]),
    };
    if (corrupt) tracks[2][5 * sizes[2] + 15] = 2;
    const auto padded = [](uint32_t count) { return (count + frames_per_hunk - 1) / frames_per_hunk * frames_per_hunk; };
    uint32_t total_frames = 0;
    for (const uint32_t count : frames) total_frames += padded(count);
    const uint32_t hunks = total_frames / frames_per_hunk;
    std::vector<uint8_t> image(size_t{hunks + 1} * hunk);
    const auto big_endian = [&](size_t at, uint64_t value, unsigned bytes) {
        for (unsigned i = 0; i < bytes; ++i) {
            image[at + bytes - 1 - i] = uint8_t(value);
            value >>= 8;
        }
    };
    std::memcpy(image.data(), "MComprHD", 8);
    big_endian(8, header_bytes, 4);
    big_endian(12, 5, 4);
    big_endian(32, uint64_t{total_frames} * unit, 8);
    big_endian(40, header_bytes, 8);
    big_endian(48, metadata_start, 8);
    big_endian(56, hunk, 4);
    big_endian(60, unit, 4);
    for (uint32_t i = 0; i < hunks; ++i) big_endian(header_bytes + i * 4, i + 1, 4);

    size_t metadata = metadata_start;
    uint32_t logical = 0;
    for (size_t i = 0; i < tracks.size(); ++i) {
        const uint32_t count = frames[i];
        // PAD is a gap counted in FRAMES (none here); the four-frame alignment is implicit.
        const auto label = std::format("TRACK:{} TYPE:{} SUBTYPE:NONE FRAMES:{} PAD:0 PREGAP:0 PGTYPE:NONE PGSUB:NONE POSTGAP:0",
                                       i + 1, types[i], count);
        const size_t next = metadata + 16 + label.size() + 1;
        std::memcpy(image.data() + metadata, "CHGD", 4);
        big_endian(metadata + 4, label.size() + 1, 4);
        big_endian(metadata + 8, i + 1 == tracks.size() ? 0 : next, 8);
        std::memcpy(image.data() + metadata + 16, label.c_str(), label.size() + 1);
        metadata = next;
        for (uint32_t k = 0; k < count; ++k)
            std::memcpy(image.data() + hunk + size_t{logical + k} * unit, tracks[i].data() + size_t{k} * sizes[i], sizes[i]);
        logical += padded(count);
    }
    write_file(path, image);
}

constexpr std::string_view kCue =
    "REM SINGLE-DENSITY AREA\r\n"
    "FILE \"disc (Track 1).bin\" BINARY\r\n  TRACK 01 MODE1/2352\r\n    INDEX 01 00:00:00\r\n"
    "FILE \"disc (Track 2).bin\" BINARY\r\n  TRACK 02 AUDIO\r\n    INDEX 00 00:00:00\r\n    INDEX 01 00:00:02\r\n"
    "REM HIGH-DENSITY AREA\r\n"
    "FILE \"disc (Track 3).bin\" BINARY\r\n  TRACK 03 MODE1/2352\r\n    INDEX 01 00:00:00\r\n"
    "FILE \"disc (Track 4).bin\" BINARY\r\n  TRACK 04 AUDIO\r\n    INDEX 00 00:00:00\r\n    INDEX 01 00:00:02\r\n"
    "FILE \"disc (Track 5).bin\" BINARY\r\n  TRACK 05 MODE1/2352\r\n    INDEX 00 00:00:00\r\n    INDEX 01 00:00:03\r\n";

// Minimal uncompressed CHDv5 with CHGD metadata. Its first two tracks
// require alignment, and track 2 has a gap counted in its FRAMES field.
void write_gd_chd(const std::filesystem::path& path, const SyntheticDisc& disc) {
    constexpr size_t unit = 2448, hunk = 4 * unit, header = 124, units = 96;
    std::vector<uint8_t> image(hunk + units * unit);
    const auto big_endian = [&](size_t offset, size_t bytes, uint64_t value) {
        while (bytes != 0) {
            image[offset + --bytes] = static_cast<uint8_t>(value);
            value >>= 8;
        }
    };
    std::memcpy(image.data(), "MComprHD", 8);
    big_endian(8, 4, header);
    big_endian(12, 4, 5);
    big_endian(32, 8, units * unit);
    big_endian(40, 8, header);
    const size_t metadata = header + units;
    big_endian(48, 8, metadata);
    big_endian(56, 4, hunk);
    big_endian(60, 4, unit);
    for (size_t index = 0; index < units / 4; ++index)
        big_endian(header + index * 4, 4, index + 1);

    constexpr unsigned frames[]{5, 14, 40, 10, 20};
    size_t at = metadata, frame = 0;
    for (size_t track = 0; track < std::size(frames); ++track) {
        const unsigned count = frames[track];
        const unsigned pad = track == 1 ? 8 : 0;
        const bool audio = track == 1 || track == 3;
        const auto text = std::format("TRACK:{} TYPE:{} SUBTYPE:NONE FRAMES:{} PAD:{} PREGAP:0 PGTYPE:MODE1 PGSUB:NONE POSTGAP:0",
                                      track + 1, audio ? "AUDIO" : "MODE1_RAW", count, pad);
        const size_t next = at + 16 + text.size() + 1;
        std::memcpy(image.data() + at, "CHGD", 4);
        big_endian(at + 4, 4, text.size() + 1);
        big_endian(at + 8, 8, track + 1 < std::size(frames) ? next : 0);
        std::memcpy(image.data() + at + 16, text.c_str(), text.size() + 1);
        at = next;
        if (!audio) {
            const uint32_t lba = track == 0 ? 0 : track == 2 ? 45000 : 45050;
            const auto raw = raw_track(lba == 0 ? nullptr : disc.at(lba), lba, count);
            for (size_t sector = 0; sector < count; ++sector)
                std::memcpy(image.data() + hunk + (frame + sector) * unit, raw.data() + sector * 2352, 2352);
        }
        frame += (count + 3) & ~3u;
    }
    write_file(path, image);
}

void check_disc_contents(const GdRom& disc, const SyntheticDisc& s) {
    const auto ip_bin = disc.system_area();
    CHECK(ip_bin.has_value());
    if (ip_bin) {
        CHECK(ip_bin->size() == kIpBinSize);
        const auto ip = IpBin::parse(*ip_bin);
        CHECK(ip && ip->boot_file == "1ST_READ.BIN");
    }
    const auto files = disc.files();
    CHECK(files.has_value());
    if (!files) {
        std::println(stderr, "  {}", files.error());
        return;
    }
    CHECK(files->size() == 3);
    if (files->size() != 3) return;
    CHECK((*files)[0].path == "1ST_READ.BIN" && (*files)[0].sector == SyntheticDisc::kBoot);
    CHECK((*files)[1].path == "DATA/DEEP.DAT" && (*files)[1].size == 2048);
    CHECK((*files)[2].path == "README" && (*files)[2].size == 5);
    CHECK(disc.read_file((*files)[0]) == s.boot);
    CHECK(disc.read_file((*files)[1]) == s.deep);
    CHECK(disc.read_file((*files)[2]) == s.readme);
}

void test_gdrom() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / (std::string("qilin_") + rt::app_name() + "_tests");
    fs::remove_all(dir);
    fs::create_directories(dir);
    SyntheticDisc s;
    const uint8_t* t3 = s.at(45000);
    const uint8_t* t5 = s.at(45050);

    // ---- Redump CUE, raw sectors ----
    write_file(dir / "disc (Track 1).bin", raw_track(nullptr, 0, 4));
    write_file(dir / "disc (Track 2).bin", std::vector<uint8_t>(size_t(6) * 2352, 0x11));
    write_file(dir / "disc (Track 3).bin", raw_track(t3, 45000, SyntheticDisc::kTrack3Sectors));
    write_file(dir / "disc (Track 4).bin", std::vector<uint8_t>(size_t(SyntheticDisc::kTrack4Sectors) * 2352, 0x22));
    write_file(dir / "disc (Track 5).bin", raw_track(t5, 45050, SyntheticDisc::kTrack5Sectors));
    write_file(dir / "disc.cue", kCue);
    {
        const auto disc = GdRom::open(dir / "disc.cue");
        CHECK(disc.has_value());
        if (disc) {
            CHECK(disc->tracks.size() == 5);
            CHECK(disc->tracks[0].start == 0 && disc->tracks[1].start == 4 && !disc->tracks[1].data);
            CHECK(disc->tracks[2].start == 45000 && disc->tracks[2].high_density && disc->tracks[2].data);
            CHECK(disc->tracks[3].start == 45040 && !disc->tracks[3].data);
            CHECK(disc->tracks[4].start == 45050 && disc->tracks[4].sectors == 20);
            check_disc_contents(*disc, s);
            const auto files = disc->files();
            if (files) CHECK(to_json(*disc, *IpBin::parse(*disc->system_area()), *files).contains("\"track\": 5"));
            // Reads outside data tracks fail, with the reason.
            std::vector<uint8_t> one(2048);
            CHECK(!disc->read(45045, 1, one));   // audio
            CHECK(!disc->read(45070, 1, one));   // past the end
            CHECK(!disc->read(44999, 1, one));   // between the areas
            std::vector<uint8_t> across(size_t(2) * 2048);
            std::fill(across.begin(), across.end(), uint8_t{0xAB});
            CHECK(!disc->read(45039, 2, across));  // runs into the audio track
            CHECK(std::ranges::all_of(across, [](uint8_t byte) { return byte == 0xAB; }));
            CHECK(disc->read(45038, 2, across).has_value());
        }
    }
    // The same sheet saved as UTF-16 (little- and big-endian, with the byte-order mark) and with
    // classic Mac line ends (CR alone): the same disc.
    {
        for (const bool little : {true, false}) {
            std::string utf16 = little ? "\xFF\xFE" : "\xFE\xFF";
            for (const char ch : kCue) utf16 += little ? std::string{ch, '\0'} : std::string{'\0', ch};
            write_file(dir / "utf16.cue", utf16);
            const auto disc = GdRom::open(dir / "utf16.cue");
            CHECK(disc.has_value() && disc->tracks.size() == 5);
        }
        std::string cr(kCue);
        std::erase(cr, '\n');
        write_file(dir / "cr.cue", cr);
        const auto disc = GdRom::open(dir / "cr.cue");
        CHECK(disc.has_value() && disc->tracks.size() == 5 && disc->tracks[4].start == 45050);
    }

    // ---- CHD hunk boundaries, mixed raw and cooked tracks, and revisits ----
    write_synthetic_chd(dir / "disc.chd", s, false);
    {
        const auto disc = GdRom::open(dir / "disc.chd");
        CHECK(disc.has_value());
        if (disc) {
            check_disc_contents(*disc, s);
            std::array<uint8_t, 12 * 2048> span{};
            CHECK(disc->read(45002, 12, span).has_value());
            CHECK(std::memcmp(span.data(), s.at(45002), span.size()) == 0);
            std::array<uint8_t, 2048> one{};
            for (uint32_t sector : {45001u, 45009u, 45053u, 45013u, 45001u, 45053u}) {
                CHECK(disc->read(sector, 1, one).has_value());
                CHECK(std::memcmp(one.data(), s.at(sector), one.size()) == 0);
            }
            span.fill(0xA5);
            CHECK(!disc->read(45039, 12, span));
            CHECK(std::ranges::all_of(span, [](uint8_t byte) { return byte == 0xA5; }));

            auto drive = shinobi::Drive::of_image(*disc);
            const auto await_batch = [&](uint32_t sector, uint32_t count, uint8_t* out) {
                const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                do {
                    if (drive->read_prefetched(sector, count, out)) return true;
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                } while (std::chrono::steady_clock::now() < end);
                return false;
            };
            drive->prefetch(45004, 16);
            CHECK(await_batch(45015, 3, span.data()));
            CHECK(std::memcmp(span.data(), s.at(45015), 3 * 2048) == 0);
            // A stream requesting smaller pieces keeps the tail of the
            // window even when the next read-ahead hint overlaps it.
            drive->prefetch(45018, 16);
            CHECK(drive->read_prefetched(45018, 2, span.data()));
            CHECK(std::memcmp(span.data(), s.at(45018), 2 * 2048) == 0);
            drive->discard_prefetch();
            drive->prefetch(45000, 16);
            drive->discard_prefetch();
            drive->prefetch(45054, 4);
            CHECK(await_batch(45055, 1, one.data()));
            CHECK(std::memcmp(one.data(), s.at(45055), one.size()) == 0);
            span.fill(0x6C);
            CHECK(!drive->read_prefetched(45000, 1, span.data()));
            CHECK(std::ranges::all_of(span, [](uint8_t b) { return b == 0x6C; }));
        }
    }
    // ---- a CHD made as an ordinary CD's: said, with what to do, not as a damaged file ----
    {
        std::ifstream whole(dir / "disc.chd", std::ios::binary);
        std::string image{std::istreambuf_iterator<char>(whole), {}};
        for (size_t at = 0; (at = image.find("CHGD", at)) != std::string::npos; at += 4) image.replace(at, 4, "CHT2");
        write_file(dir / "as-a-cd.chd", image);
        const auto disc = GdRom::open(dir / "as-a-cd.chd");
        CHECK(!disc && disc.error().contains("as an ordinary CD's") && disc.error().contains("chdman createcd"));
    }
    write_synthetic_chd(dir / "damaged.chd", s, true);
    {
        const auto disc = GdRom::open(dir / "damaged.chd");
        CHECK(disc.has_value());
        if (disc) {
            std::array<uint8_t, 4 * 2048> span{};
            const auto result = disc->read(45003, 4, span);
            CHECK(!result && result.error().contains("45005") && result.error().contains("invalid Mode 1"));
            auto drive = shinobi::Drive::of_image(*disc);
            drive->prefetch(45003, 4);  // includes a bad sector beyond the current DMA
            CHECK(drive->read_many(45003, 1, span.data()));
            CHECK(std::memcmp(span.data(), s.at(45003), 2048) == 0);
            CHECK(!drive->read_many(45005, 1, span.data()) && drive->error().contains("45005"));
        }
    }

    // ---- the same disc as a GDI with cooked data tracks ----
    write_file(dir / "track03.iso", std::span(t3, size_t(SyntheticDisc::kTrack3Sectors) * 2048));
    write_file(dir / "track05.iso", std::span(t5, size_t(SyntheticDisc::kTrack5Sectors) * 2048));
    write_file(dir / "disc.gdi", "5\n"
                                 "1 0 4 2352 \"disc (Track 1).bin\" 0\n"
                                 "2 4 0 2352 \"disc (Track 2).bin\" 0\n"
                                 "3 45000 4 2048 track03.iso 0\n"
                                 "4 45040 0 2352 \"disc (Track 4).bin\" 0\n"
                                 "5 45050 4 2048 track05.iso 0\n");
    {
        const auto disc = GdRom::open(dir / "disc.gdi");
        CHECK(disc.has_value());
        if (disc) {
            CHECK(disc->tracks.size() == 5 && disc->tracks[4].start == 45050 && disc->tracks[4].sector_size == 2048);
            check_disc_contents(*disc, s);
        }
        else std::println(stderr, "  {}", disc.error());
    }

    // ---- a raw data track past 99 minutes: the header's minute goes on in hex (0xA2 is 102) ----
    // (18 Wheeler's disc has its boot file at sector 547,944, minute 0xC1; the reader refused it.)
    write_file(dir / "far (Track 6).bin", raw_track(nullptr, 460000, 4));
    write_file(dir / "far.gdi", "6\n"
                                "1 0 4 2352 \"disc (Track 1).bin\" 0\n"
                                "2 4 0 2352 \"disc (Track 2).bin\" 0\n"
                                "3 45000 4 2048 track03.iso 0\n"
                                "4 45040 0 2352 \"disc (Track 4).bin\" 0\n"
                                "5 45050 4 2048 track05.iso 0\n"
                                "6 460000 4 2352 \"far (Track 6).bin\" 0\n");
    {
        const auto disc = GdRom::open(dir / "far.gdi");
        CHECK(disc.has_value());
        if (disc) {
            std::array<uint8_t, 2 * 2048> two{};
            const auto read = disc->read(460002, 2, two);
            CHECK(read.has_value());
            if (!read) std::println(stderr, "  {}", read.error());
        } else {
            std::println(stderr, "  {}", disc.error());
        }
    }

    // ---- the same layout in a CHD ----
    write_gd_chd(dir / "gapped.chd", s);
    {
        const auto disc = GdRom::open(dir / "gapped.chd");
        CHECK(disc.has_value());
        if (disc && disc->tracks.size() == 5) {
            CHECK(disc->tracks[1].start == 5 && disc->tracks[1].end() == 11 && disc->tracks[1].chd_frame == 8);
            CHECK(disc->tracks[2].chd_frame == 24 && disc->tracks[4].chd_frame == 76);
            CHECK(disc->read_audio(10, 1).has_value());
            CHECK(!disc->read_audio(11, 1).has_value());
            check_disc_contents(*disc, s);
        } else if (!disc) std::println(stderr, "  {}", disc.error());
        else CHECK(disc->tracks.size() == 5);
    }


    // ---- images that must be refused ----
    const auto refused = [&](std::string_view name, std::string_view text) {
        write_file(dir / name, text);
        return !GdRom::open(dir / name).has_value();
    };
    std::string cue(kCue);
    const auto without = [&](std::string_view part) {
        std::string c = cue;
        const size_t at = c.find(part);
        CHECK(at != std::string::npos);
        if (at != std::string::npos) c.erase(at, part.size());
        return c;
    };
    cue = without("REM SINGLE-DENSITY AREA\r\n");
    CHECK(refused("no-remarks.cue", without("REM HIGH-DENSITY AREA\r\n")));
    cue = kCue;
    CHECK(refused("no-hd.cue", without("REM HIGH-DENSITY AREA\r\n")));
    CHECK(refused("missing-file.cue", "REM SINGLE-DENSITY AREA\nFILE \"nope.bin\" BINARY\n  TRACK 01 MODE1/2352\n"));
    CHECK(!refused("metadata.cue", std::string(kCue) + "SONGWRITER \"x\"\n"));
    CHECK(refused("junk.cue", std::string(kCue) + "NOT_A_CUE_COMMAND \"x\"\n"));
    CHECK(refused("short.gdi", "3\n1 0 4 2352 \"disc (Track 1).bin\" 0\n"));
    CHECK(refused("two-tracks.gdi", "2\n1 0 4 2352 \"disc (Track 1).bin\" 0\n2 4 0 2352 \"disc (Track 2).bin\" 0\n"));
    CHECK(!GdRom::open(dir / "disc.iso").has_value());
    CHECK(!GdRom::open(dir / "absent.cue").has_value());

    // A track file that isn't whole sectors.
    {
        std::vector<uint8_t> t1 = raw_track(nullptr, 0, 4);
        t1.pop_back();
        write_file(dir / "disc (Track 1).bin", t1);
        CHECK(!GdRom::open(dir / "disc.cue").has_value());
        // An empty one (a failed copy): said so, not "isn't a whole number of sectors".
        write_file(dir / "disc (Track 1).bin", std::vector<uint8_t>{});
        const auto empty = GdRom::open(dir / "disc.cue");
        CHECK(!empty.has_value() && empty.error().contains("empty (0 bytes)"));
        write_file(dir / "disc (Track 1).bin", raw_track(nullptr, 0, 4));
    }
    // A raw sector whose header says it belongs elsewhere: the layout is wrong, so stop.
    {
        write_file(dir / "disc (Track 5).bin", raw_track(t5, 45051, SyntheticDisc::kTrack5Sectors));
        const auto disc = GdRom::open(dir / "disc.cue");
        CHECK(disc.has_value());
        if (disc) {
            const auto files = disc->files();
            CHECK(files.has_value());
            if (files) CHECK(!disc->read_file((*files)[0]).has_value());
        }
        // ... or that isn't Mode 1.
        std::vector<uint8_t> t5raw = raw_track(t5, 45050, SyntheticDisc::kTrack5Sectors);
        t5raw[size_t(5) * 2352 + 15] = 2;
        write_file(dir / "disc (Track 5).bin", t5raw);
        const auto disc2 = GdRom::open(dir / "disc.cue");
        if (disc2) {
            const auto files = disc2->files();
            if (files) CHECK(!disc2->read_file((*files)[0]).has_value());
        }
    }
    // A file name that would escape the output folder when extracted.
    {
        SyntheticDisc evil;
        uint8_t* sub = evil.at(SyntheticDisc::kSub);
        std::memset(sub, 0, 2048);
        SyntheticDisc::record(sub, "../X.DAT;1", SyntheticDisc::kDeep, 2048, false);
        write_file(dir / "disc (Track 3).bin", raw_track(evil.at(45000), 45000, SyntheticDisc::kTrack3Sectors));
        const auto disc = GdRom::open(dir / "disc.cue");
        CHECK(disc.has_value());
        if (disc) CHECK(!disc->files().has_value());
    }
    // Names Windows would change (a trailing space or dot) or open as a device (NUL, COM1.BIN).
    for (const char* name : {"X.DAT ;1", "DIR.", "NUL;1", "com1.bin;1", " X.DAT;1"}) {
        SyntheticDisc odd;
        uint8_t* sub = odd.at(SyntheticDisc::kSub);
        std::memset(sub, 0, 2048);
        const bool directory = std::string_view(name) == "DIR.";
        SyntheticDisc::record(sub, name, directory ? SyntheticDisc::kSub : SyntheticDisc::kDeep, 2048, directory);
        write_file(dir / "disc (Track 3).bin", raw_track(odd.at(45000), 45000, SyntheticDisc::kTrack3Sectors));
        const auto disc = GdRom::open(dir / "disc.cue");
        CHECK(disc.has_value());
        if (disc) CHECK(!disc->files().has_value());
    }
    // A directory whose record points back at itself: refused at once, not walked ~55^7 times.
    {
        SyntheticDisc loop;
        uint8_t* sub = loop.at(SyntheticDisc::kSub);
        std::memset(sub, 0, 2048);
        size_t pos = SyntheticDisc::record(sub, std::string_view("\0", 1), SyntheticDisc::kSub, 2048, true);
        pos += SyntheticDisc::record(sub + pos, std::string_view("\1", 1), SyntheticDisc::kRoot, 2048, true);
        SyntheticDisc::record(sub + pos, "AGAIN", SyntheticDisc::kSub, 2048, true);
        write_file(dir / "disc (Track 3).bin", raw_track(loop.at(45000), 45000, SyntheticDisc::kTrack3Sectors));
        const auto disc = GdRom::open(dir / "disc.cue");
        CHECK(disc.has_value());
        if (disc) {
            const auto files = disc->files();
            CHECK(!files.has_value() && files.error().find("loop") != std::string::npos);
        }
    }
    // Extended attributes take an entire logical block before the file data.
    {
        SyntheticDisc xar;
        uint8_t* sub = xar.at(SyntheticDisc::kSub);
        size_t pos = SyntheticDisc::record(sub, std::string_view("\0", 1), SyntheticDisc::kSub, 2048, true);
        pos += SyntheticDisc::record(sub + pos, std::string_view("\1", 1), SyntheticDisc::kRoot, 2048, true);
        sub[pos + 1] = 1;  // DEEP.DAT's record: one block of extended attributes
        std::memcpy(xar.at(SyntheticDisc::kDeep + 1), xar.deep.data(), xar.deep.size());
        write_file(dir / "disc (Track 3).bin", raw_track(xar.at(45000), 45000, SyntheticDisc::kTrack3Sectors));
        const auto disc = GdRom::open(dir / "disc.cue");
        CHECK(disc.has_value());
        if (disc) {
            const auto files = disc->files();
            CHECK(files && files->size() == 3 && (*files)[1].sector == SyntheticDisc::kDeep + 1);
            if (files && files->size() == 3) CHECK(disc->read_file((*files)[1]) == xar.deep);
        }
    }
    // The ordinary disc still reads (the cases above left a crafted track 3 behind).
    {
        SyntheticDisc plain;
        write_file(dir / "disc (Track 3).bin", raw_track(plain.at(45000), 45000, SyntheticDisc::kTrack3Sectors));
        const auto disc = GdRom::open(dir / "disc.cue");
        CHECK(disc.has_value() && disc->files().has_value());
    }
    // A track's file gone after the image was opened: the read names it.
    {
        const auto disc = GdRom::open(dir / "disc.cue");
        std::error_code ec;
        fs::remove(dir / "disc (Track 3).bin", ec);
        CHECK(disc.has_value() && !ec);
        if (disc) {
            std::vector<uint8_t> one(2048);
            const auto gone = disc->read(45010, 1, one);
            CHECK(!gone && gone.error().starts_with("cannot open ") && gone.error().ends_with("disc (Track 3).bin"));
        }
    }
    fs::remove_all(dir);
}

// The launcher's identify contract (identify.hpp; tools/player-kit/launcher/ADOPTING.md):
// the supported disc, another build, an unknown version, a disc without the
// program, and inputs that can't be read; and .chd images libchdr refuses.
void test_identify() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / (std::string("qilin_") + rt::app_name() + "_identify");
    fs::remove_all(dir);
    fs::create_directories(dir);
    SyntheticDisc s;
    const auto write_disc = [&](uint32_t track5_at) {
        write_file(dir / "disc (Track 1).bin", raw_track(nullptr, 0, 4));
        write_file(dir / "disc (Track 2).bin", std::vector<uint8_t>(size_t(6) * 2352, 0x11));
        write_file(dir / "disc (Track 3).bin", raw_track(s.at(45000), 45000, SyntheticDisc::kTrack3Sectors));
        write_file(dir / "disc (Track 4).bin", std::vector<uint8_t>(size_t(SyntheticDisc::kTrack4Sectors) * 2352, 0x22));
        write_file(dir / "disc (Track 5).bin", raw_track(s.at(45050), track5_at, SyntheticDisc::kTrack5Sectors));
        write_file(dir / "disc.cue", kCue);
    };
    write_disc(45050);
    const fs::path cue = dir / "disc.cue";
    const std::string sha = sha256_hex(s.boot);
    const std::string zero(64, '0');
    const SupportedDisc discs[] = {
        {"Fixture (World)", "T-00000", "V1.002", "1ST_READ.BIN", sha, "", ""},
        {"Other Game (Europe)", "T-99999", "V2.010", "1ST_READ.BIN", zero, "", ""},
    };
    const SupportedDisc other_first[] = {
        {"Fixture (World)", "T-00000", "V1.002", "1ST_READ.BIN", zero, "", ""},
        {"Other Game (Europe)", "T-99999", "V2.010", "1ST_READ.BIN", sha, "", ""},
    };
    const SupportedDisc elsewhere[] = {{"Fixture (World)", "T-00001", "V1.002", "ALT.BIN", zero, "", ""}};
    const SupportedDisc renamed[] = {{"Fixture (World)", "T-00000", "V1.001", "ALT.BIN", sha, "", ""}};
    const SupportedDisc launcher_only[] = {{"Fixture (World)", "T-00000", "V1.001", "ALT.BIN", zero, "", ""}};

    const Identity right = identify(cue, "Fixture (World)", discs);
    CHECK(right.ok && right.code == 0 && right.title == "Fixture (World)" && right.id == "T-00000" && right.version == "1.002");
    CHECK(right.message == "This is Fixture (World), T-00000 version 1.002: the right disc.");
    const Identity any = identify(cue, "", discs);
    CHECK(any.ok && any.code == 0);
    const Identity reissue = identify(cue, "Fixture (World)", renamed);
    CHECK(reissue.ok && reissue.checked && reissue.version == "1.002" && reissue.message.contains("under 1ST_READ.BIN"));
    CHECK(!identify(cue, "", launcher_only).ok);
    const GdFile alternate_files[] = {{"1st_read.bin", 0, 0}, {"msr.Bin", 0, 0}, {"sound/manatee.drv", 0, 0}};
    CHECK(game_program(alternate_files, "MSR.BIN", "1st_READ.bin;1") == &alternate_files[1]);
    CHECK(game_program(alternate_files, "ALT.BIN", "1st_READ.bin;1") == &alternate_files[0]);
    CHECK(game_program(alternate_files, "ALT.BIN", "SOUND/MANATEE.DRV") == nullptr);
    CHECK(disc_file(alternate_files, "SOUND/MANATEE.DRV") == &alternate_files[2]);
    // Another build's disc: readable, not the supported one.
    const Identity other = identify(cue, "Fixture (World)", other_first);
    CHECK(!other.ok && other.code == 3 && other.title == "Other Game (Europe)");
    CHECK(other.message == "This is Other Game (Europe). This download is for Fixture (World), T-00000 version 1.002.");
    // A version nobody knows: what the bootstrap says, and what's needed.
    const Identity unknown = identify(cue, "Other Game (Europe)", std::span(discs + 1, 1));
    CHECK(!unknown.ok && unknown.code == 3 && unknown.title == "A SYNTHETIC DISC" && unknown.id == "T-00000" && unknown.version == "1.002");
    CHECK(unknown.message == "This disc isn't a version this download knows. It is a .cue image whose bootstrap says it is A SYNTHETIC "
                             "DISC, product T-00000, version 1.002, regions Japan, USA and Europe. This download is for Other Game "
                             "(Europe), T-99999 version 2.010.");
    // Without --build: every disc this download is for.
    const Identity unknown_any = identify(cue, "", std::span(discs + 1, 1));
    CHECK(unknown_any.code == 3 && unknown_any.message.ends_with("Europe. This download is for Other Game (Europe), T-99999 version 2.010."));
    // A Dreamcast disc without the game's program.
    const Identity absent = identify(cue, "Fixture (World)", elsewhere);
    CHECK(!absent.ok && absent.code == 3 && absent.title == "A SYNTHETIC DISC");
    CHECK(absent.message == "This disc (A SYNTHETIC DISC, product T-00000, version 1.002, regions Japan, USA and Europe) has no ALT.BIN, "
                            "the game's program. This download is for Fixture (World), T-00001 version 1.002.");
    CHECK(identify(cue, "No Such Build", discs).code == 2);
    // Another release of a supported game: the bootstrap names the game (its title, or its product
    // number's family) and the disc has its program, which none of the known builds is. It is built
    // unchecked: exit 0, "checked": false, and the hashes to report.
    const SupportedDisc by_title[] = {
        {"Fixture (USA)", "MK-51000", "V1.000", "1ST_READ.BIN", zero, "A Synthetic  Disc", "https://example.invalid/issues"}};
    const Identity unchecked = identify(cue, "Fixture (USA)", by_title);
    CHECK(unchecked.ok && unchecked.code == 0 && !unchecked.checked && unchecked.title == "Fixture (Japan, USA and Europe)" &&
          unchecked.id == "T-00000" && unchecked.version == "1.002");
    CHECK(unchecked.message.starts_with("This is Fixture (Japan, USA and Europe), T-00000 version 1.002 (1ST_READ.BIN): a release of the "
                                        "game this port has no description of, so it is built as an experimental build."));
    CHECK(unchecked.message.ends_with("please report it at https://example.invalid/issues, with the game's message or with these: " +
                                      unchecked.report + "."));
    CHECK(unchecked.report.starts_with("1ST_READ.BIN SHA-256 " + sha + ", IP.BIN SHA-256 ") && unchecked.report.size() == 21 + 64 + 17 + 64);
    CHECK(to_json(unchecked).ends_with(", \"checked\": false}\n"));
    CHECK(identify(cue, "", by_title).code == 0);
    const SupportedDisc by_product[] = {{"Fixture (USA)", "T-00000", "V1.000", "1ST_READ.BIN", zero, "ANOTHER GAME", ""}};
    const Identity by_number = identify(cue, "Fixture (USA)", by_product);
    CHECK(by_number.code == 0 && !by_number.checked && by_number.message.contains("please report it, with the game's message"));
    // The known build's own release (product number and version) with another program: a damaged
    // or modified dump, said so, still built unchecked.
    const SupportedDisc same_release[] = {{"Fixture (USA)", "T-00000", "V1.002", "1ST_READ.BIN", zero, "ANOTHER GAME", ""}};
    const Identity modified = identify(cue, "Fixture (USA)", same_release);
    CHECK(modified.code == 0 && !modified.checked && modified.message.contains("the release this port is made for") &&
          modified.message.contains("damaged or modified") && modified.message.contains(sha) && modified.message.contains(zero));
    // Wanted is another game: what this one is, exit 3.
    const SupportedDisc two_games[] = {{"Other Game (Europe)", "T-99999", "V2.010", "1ST_READ.BIN", zero, "", ""}, by_title[0]};
    const Identity elsewise = identify(cue, "Other Game (Europe)", two_games);
    CHECK(!elsewise.ok && elsewise.code == 3 && elsewise.title == "Fixture (Japan, USA and Europe)");
    CHECK(elsewise.message == "This is Fixture (Japan, USA and Europe), T-00000 version 1.002, a release this port has no description "
                              "of. This download is for Other Game (Europe), T-99999 version 2.010.");
    // Neither the title nor the product number: not the game (above, `unknown`).
    // The real table: this synthetic disc isn't the game.
    CHECK(supported_discs().size() == 1 && supported_discs()[0].sha256.size() == 64);
    const SupportedDisc& ours = supported_discs()[0];
    const Identity real = identify(cue, ours.title);
    CHECK(ours.version.starts_with("V"));
    CHECK(!real.ok && real.code == 3 &&
          real.message.ends_with(std::format("This download is for {}, {} version {}.", ours.title, ours.product, ours.version.substr(1))));
    // The JSON: one object, the message escaped.
    Identity quoted = right;
    quoted.message = "a \"quote\"\\ and\na line";
    CHECK(to_json(quoted) == "{\"ok\": true, \"title\": \"Fixture (World)\", \"id\": \"T-00000\", \"version\": \"1.002\", "
                             "\"message\": \"a \\\"quote\\\"\\\\ and\\na line\", \"checked\": true}\n");
    CHECK(to_json(Identity{}).starts_with("{\"ok\": false, "));
    // Text that isn't UTF-8 (a Latin-1 name, a truncated sequence, a surrogate) as U+FFFD; UTF-8 kept.
    Identity latin = right;
    latin.message = "Acc\xE8s \xC3\xA9 \xED\xA0\x80 \xE4\xBF";
    CHECK(to_json(latin).contains("\"message\": \"Acc\xEF\xBF\xBDs \xC3\xA9 \xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD \xEF\xBF\xBD\xEF\xBF\xBD\""));

    // Unreadable: the program's sectors say they are elsewhere; a missing
    // track; a missing file; a folder; a file that isn't a disc image (with a
    // name in another script); a .chd that isn't one.
    write_disc(45051);
    const Identity broken = identify(cue, "Fixture (World)", discs);
    CHECK(!broken.ok && broken.code == 2 && broken.message.starts_with("Can't read 1ST_READ.BIN from this disc"));
    fs::remove(dir / "disc (Track 5).bin");
    const Identity damaged = identify(cue, "Fixture (World)", discs);
    CHECK(!damaged.ok && damaged.code == 2 && damaged.message.starts_with("Can't read this disc image"));
    CHECK(identify(dir / "missing.cue", "", discs).code == 2);
    CHECK(identify(dir, "", discs).code == 2);
    const fs::path unicode = dir / fs::path(u8"保存.bin");
    write_file(unicode, std::string_view("\x09\x00", 2));
    const Identity not_image = identify(unicode, "", discs);
    CHECK(!not_image.ok && not_image.code == 2 && not_image.message.ends_with("isn't a disc image: choose the disc's .cue, .gdi or .chd file."));
    write_file(dir / "bad.chd", std::string(4096, 'x'));
    const auto chd = GdRom::open(dir / "bad.chd");
    CHECK(!chd.has_value() && chd.error().contains("not a CHD"));
    CHECK(identify(dir / "bad.chd", "", discs).code == 2);
    CHECK(GdRom::is_image("a.GDI") && GdRom::is_image("b.chd") && GdRom::is_image("c.Cue") && !GdRom::is_image("d.iso"));
    fs::remove_all(dir);
}

// A longjmp across frames, by hand in the shape the lifter generates: `outer`
// calls setjmp (here, a site armed by hand), then `middle`, which calls
// `inner`, which "returns" to the site with the stack pointer it had.
namespace jumps {
using namespace qilin;
constexpr uint32_t kSite = 0x8C000108u, kSp = 0x8C00F000u;
int middle_done = 0;
void inner(rt::Context& c) {
    c.r[15] = kSp;
    c.ret = kSite & 0x1FFFFFFFu;  // longjmp: back to setjmp's caller, through the physical alias as a library may
}
void middle(rt::Context& c) {
    c.r[15] = kSp - 64;
    inner(c);
    rt::returned_to(c, 0x8C000204u, 0x8C000200u);
    ++middle_done;  // never: the frame is unwound
}
// Returns how it came back from setjmp: 0 the first time, then r0.
uint32_t outer(rt::Context& c, std::vector<uint32_t>& seen) {
    rt::JumpSite site(kSite);
    for (uint32_t resume = rt::take_resume();;) {
        try {
            if (resume == kSite) goto after;
            site.arm(kSp);
            c.r[0] = 0;  // setjmp returns 0
        after:
            seen.push_back(c.r[0]);
            if (c.r[0] != 0) return c.r[0];
            c.r[0] = 7;  // longjmp's value
            middle(c);
            return 0;
        } catch (const rt::Unwind& u) {
            if (u.site == &site) {
                resume = kSite;
                continue;
            }
            throw;
        }
    }
}
}  // namespace jumps

void test_nonlocal_return() {
    using namespace jumps;
    rt::Context c{};
    std::vector<uint32_t> seen;
    CHECK(outer(c, seen) == 7);
    CHECK((seen == std::vector<uint32_t>{0, 7}));
    CHECK(middle_done == 0);
    // Out of the frame, the site is gone: the same return stops, as a site no frame holds (a
    // known setjmp site: another thread's), and a return anywhere else as a bad return.
    c.r[15] = kSp;
    c.ret = kSite;
    try {
        rt::returned_to(c, 0x8C000204u, 0x8C000200u);
        CHECK(false);
    } catch (const rt::Stop& e) {
        CHECK(e.kind == rt::Stop::Unsupported);
    }
    c.ret = 0x8C000300u;
    try {
        rt::returned_to(c, 0x8C000204u, 0x8C000200u);
        CHECK(false);
    } catch (const rt::Stop& e) {
        CHECK(e.kind == rt::Stop::BadReturn);
    }
}

// The libraries' scheduler and a task, by hand in the same shape: the
// scheduler setjmps and longjmps into the task's context, which first returns
// to the task's entry function on a stack of its own (a new guest thread);
// the task yields by a setjmp and a longjmp back, three times, then returns
// from its entry function, which has nowhere to go.
namespace threads {
using namespace qilin;
constexpr uint32_t kTask = 0x8C000400u, kYield = 0x8C000508u, kSched = 0x8C000608u;
constexpr uint32_t kTaskStack = 0x8C00E000u, kSchedStack = 0x8C00F800u;
struct Buf {
    uint32_t ret, sp;
};
Buf task_buf{kTask, kTaskStack}, sched_buf{};
std::vector<int> log;
void setjmp_(rt::Context& c, Buf& b) {
    b = {c.pr, c.r[15]};
    c.r[0] = 0;
    c.ret = c.pr;
}
void longjmp_(rt::Context& c, const Buf& b) {
    c.r[15] = b.sp;
    c.r[0] = 1;
    c.ret = b.ret;
}
void yield(rt::Context& c) {
    rt::JumpSite site(kYield);
    for (uint32_t resume = rt::take_resume();;) {
        try {
            if (resume == kYield) goto after;
            c.pr = kYield;
            site.arm(c.r[15]);
            setjmp_(c, task_buf);
            rt::returned_to(c, kYield, kYield - 4);
        after:
            if (c.r[0] == 0) {
                c.pr = 0x8C000520u;
                longjmp_(c, sched_buf);
                rt::returned_to(c, 0x8C000520u, 0x8C00051Cu);
            }
            return;
        } catch (const rt::Unwind& u) {
            if (u.site != &site) throw;
            resume = kYield;
        }
    }
}
void task(rt::Context& c) {
    const uint32_t sp = c.r[15];
    for (int i = 1; i <= 3; ++i) {
        log.push_back(i);
        c.r[15] = sp - 16;  // a frame of its own
        yield(c);
        CHECK(c.r[15] == sp - 16);
        c.r[15] = sp;
    }
    c.ret = 0x8C000700u;  // its saved PR: nowhere a frame waits
}
void scheduler(rt::Context& c, int rounds) {
    rt::JumpSite site(kSched);
    int round = 0;
    for (uint32_t resume = rt::take_resume();;) {
        try {
            if (resume == kSched) goto after;
            c.pr = kSched;
            site.arm(c.r[15]);
            setjmp_(c, sched_buf);
            rt::returned_to(c, kSched, kSched - 4);
        after:
            if (round++ < rounds) {
                log.push_back(100 + round);
                c.pr = 0x8C000620u;
                longjmp_(c, task_buf);
                rt::returned_to(c, 0x8C000620u, 0x8C00061Cu);
            }
            return;
        } catch (const rt::Unwind& u) {
            if (u.site != &site) throw;
            resume = kSched;
        }
    }
}
}  // namespace threads

// The launcher's replacement: what the game is restarted with, and its argument block.

void test_transfer_ranges() {
    using namespace shinobi::transfer;
    CHECK(read_bytes(150, 1) == 2048u);
    CHECK(!read_bytes(149, 1) && !read_bytes(150, 0));
    CHECK(read_bytes(150, 0x1FFFFF) == 0xFFFFF800u);
    CHECK(!read_bytes(150, 0x200000));  // byte count used to wrap to zero
    CHECK(read_bytes(UINT32_MAX, 151) == 151u * 2048u);
    CHECK(!read_bytes(UINT32_MAX, 152));  // sector address wrap
    CHECK(address_range(0xFFFFF800u, 2048));
    CHECK(!address_range(0xFFFFF800u, 2049));
    CHECK(!address_range(0x8C000000u, UINT32_MAX));
}

// A folder served as a disc: the file system a GD-ROM driver reads.
// The sound CPU's instructions (docs/sound.md).
void test_arm_decoder() {
    using qilin::arm::Op;
    using qilin::arm::decode;
    // mov sp, #0xB000 (an immediate rotated: 0x0B ror 20)
    auto in = decode(0xE3A0DA0Bu);
    CHECK(in.op == Op::mov && in.rd == 13 && in.imm && in.value == 0xB000u && in.cond == 14);
    // bl 0x75c from 0x148
    in = decode(0xEB000183u);
    CHECK(in.op == Op::bl && in.branch_target(0x148) == 0x75Cu);
    // ldr r0, [pc, #2908]
    in = decode(0xE59F0B5Cu);
    CHECK(in.op == Op::ldr && in.rn == 15 && in.rd == 0 && in.imm && in.value == 2908 && in.pre && in.up);
    // mrs sl, cpsr; msr cpsr_fc, sl
    in = decode(0xE10FA000u);
    CHECK(in.op == Op::mrs && in.rd == 10 && !in.spsr);
    in = decode(0xE129F00Au);
    CHECK(in.op == Op::msr && in.rm == 10 && in.fields == 9);
    // stmfd sp!, {lr}; ldm sp, {pc}^
    in = decode(0xE92D4000u);
    CHECK(in.op == Op::stm && in.rn == 13 && in.writeback && in.pre && !in.up && in.list == 0x4000);
    in = decode(0xE8DD8000u);
    CHECK(in.op == Op::ldm && in.s && in.list == 0x8000 && in.writes_pc());
    // movne r9, #0; lsl sl, sl, #2 (a mov with a shifted register)
    in = decode(0x13A09000u);
    CHECK(in.op == Op::mov && in.cond == 1);
    in = decode(0xE1A0A10Au);
    CHECK(in.op == Op::mov && in.rm == 10 && in.amount == 2 && in.shift == qilin::arm::Shift::lsl);
    // ARMv4 encodings decode, marked: ldrh r0, [r1]; umull r0, r1, r2, r3
    in = decode(0xE1D100B0u);
    CHECK(in.op == Op::ldrh && in.armv4);
    in = decode(0xE0810392u);
    CHECK(in.op == Op::umull && in.armv4);
    // A compare without S isn't one: undefined.
    CHECK(decode(0x03020100u).op == Op::undefined);
    // ldrb pc, [r0]: a load into the pc, as the lifter emits it (the flow ends there).
    in = decode(0xE5D0F000u);
    CHECK(in.op == Op::ldrb && in.rd == 15 && in.writes_pc());
}

// The sound driver's jumps into straight-line code (`add rP, pc, #0; add pc, rP, rI`): with the
// index masked just before (0x5ed4), and loaded from memory (0xa94). Both become switches over
// their entries, not returns.
void test_arm_lifter_jumps() {
    const uint32_t words[] = {
        0xEA000006u,  // 00 b 0x20
        0xEA00000Du,  // 04 b 0x40
        0xE1A0F00Eu, 0xE1A0F00Eu, 0xE1A0F00Eu, 0xE1A0F00Eu, 0xE1A0F00Eu, 0xE1A0F00Eu,  // 08-1c mov pc, lr
        0xE200000Cu,  // 20 and r0, r0, #0xc
        0xE28F3000u,  // 24 add r3, pc, #0
        0xE083F000u,  // 28 add pc, r3, r0
        0xE1A04084u,  // 2c mov r4, r4, lsl #1
        0xEA000001u,  // 30 b 0x3c
        0xE1A00000u,  // 34 nop
        0xE1A040A4u,  // 38 mov r4, r4, lsr #1
        0xE1A0F00Eu,  // 3c mov pc, lr
        0xE5D5103Du,  // 40 ldrb r1, [r5, #0x3d]
        0xE28F2000u,  // 44 add r2, pc, #0
        0xE082F001u,  // 48 add pc, r2, r1
        0xE1A04084u,  // 4c mov r4, r4, lsl #1
        0xEA000001u,  // 50 b 0x5c
        0xE1A00000u,  // 54 nop
        0xE1A040A4u,  // 58 mov r4, r4, lsr #1
        0xE5854034u,  // 5c str r4, [r5, #0x34]
        0xE1A0F00Eu,  // 60 mov pc, lr
        0x00000068u,  // 64 absolute dispatch table
        0xE92D8000u,  // 68 stmdb sp!, {pc}
        0xE1A00000u,  // 6c nop
        0xEA000000u,  // 70 b 0x78
        0xE1A0F00Eu,  // 74 mov pc, lr
        0xE8BD8000u,  // 78 ldmia sp!, {pc}
    };
    qilin::arm::Image image;
    for (const uint32_t w : words)
        for (int b = 0; b < 4; ++b) image.bytes.push_back(static_cast<uint8_t>(w >> (8 * b)));
    qilin::arm::ArmLifter lifter(image);
    constexpr qilin::arm::DispatchTable dispatch[] = {{0x64, 1, false}};
    lifter.run(dispatch);
    const auto& fns = lifter.functions();
    CHECK(fns.contains(0x00) && fns.contains(0x04));
    if (!fns.contains(0x00) || !fns.contains(0x04)) return;
    const auto& masked = fns.at(0x00).tables;
    CHECK(masked.contains(0x28) && masked.at(0x28) == std::vector<uint32_t>({0x2C, 0x30, 0x34, 0x38}));
    const auto& loaded = fns.at(0x04).tables;
    CHECK(loaded.contains(0x48) && loaded.at(0x48) == std::vector<uint32_t>({0x4C, 0x50, 0x54, 0x58, 0x5C, 0x60}));
    const std::string code = lifter.emit(fns.at(0x00));
    CHECK(code.contains("switch (r) { case 0x0000002cu: goto L_00002c; "));
    CHECK(code.contains("default: rt::stop(rt::Stop::BadJump, 0x00000028u, r); }"));
    CHECK(fns.contains(0x68) && fns.contains(0x78));
    if (fns.contains(0x68)) {
        CHECK(fns.at(0x68).insns.contains(0x74));
        CHECK(lifter.emit(fns.at(0x68)).contains("arm_000078(c); rt::returned_to(c, 0x00000074u, 0x00000070u);"));
    }
    // A word read past the driver's end is an error naming it, never a read beyond the bytes.
    bool threw = false;
    try {
        (void)image.u32(static_cast<uint32_t>(image.bytes.size()));
    } catch (const std::out_of_range&) {
        threw = true;
    }
    CHECK(threw);
    // A known-build dispatch table running past the driver is refused (its entries would be lost).
    threw = false;
    try {
        constexpr qilin::arm::DispatchTable past[] = {{0x78, 2, false}};
        qilin::arm::ArmLifter(image).run(past);
    } catch (const std::runtime_error& e) {
        threw = std::string_view(e.what()).contains("past the driver's end");
    }
    CHECK(threw);
    // `add r3, pc, #0x400` points past the driver: no jump into code there (and no read past it).
    {
        qilin::arm::Image far;
        const uint32_t far_words[] = {0xEA000006u, 0xE1A0F00Eu, 0xE1A0F00Eu, 0xE1A0F00Eu, 0xE1A0F00Eu, 0xE1A0F00Eu,
                                 0xE1A0F00Eu, 0xE1A0F00Eu, 0xE28F3B01u /* 20 add r3, pc, #0x400 */,
                                 0xE083F001u /* 24 add pc, r3, r1 */, 0xE1A0F00Eu};
        for (const uint32_t w : far_words)
            for (int b = 0; b < 4; ++b) far.bytes.push_back(static_cast<uint8_t>(w >> (8 * b)));
        qilin::arm::ArmLifter far_lifter(far);
        far_lifter.run();
        CHECK(far_lifter.functions().contains(0x00) && far_lifter.functions().at(0x00).tables.empty());
    }
    // ldmia r0,{} (no registers): unpredictable, so the lifted code stops there rather than reading.
    {
        qilin::arm::Image empty;
        for (const uint32_t w : {0xE8900000u, 0xE1A0F00Eu})
            for (int k = 0; k < 4; ++k) empty.bytes.push_back(static_cast<uint8_t>(w >> (8 * k)));
        qilin::arm::ArmLifter empty_lifter(empty);
        empty_lifter.run();
        CHECK(empty_lifter.functions().contains(0x00));
        if (empty_lifter.functions().contains(0x00))
            CHECK(empty_lifter.emit(empty_lifter.functions().at(0x00)).contains("rt::stop(rt::Stop::Undefined, 0x00000000u, 0xe8900000u);  // an empty register list"));
    }
    // str r0,[r0],#4 stores r0 as it was before the write-back; ldr pc,[r1] jumps to a word address.
    {
        qilin::arm::Image stores;
        for (const uint32_t w : {0xE4800004u, 0xE591F000u})
            for (int k = 0; k < 4; ++k) stores.bytes.push_back(static_cast<uint8_t>(w >> (8 * k)));
        qilin::arm::ArmLifter stores_lifter(stores);
        stores_lifter.run();
        CHECK(stores_lifter.functions().contains(0x00));
        if (stores_lifter.functions().contains(0x00)) {
            const std::string stored = stores_lifter.emit(stores_lifter.functions().at(0x00));
            CHECK(stored.contains("const uint32_t v = c.r[0]; c.r[0] = base + off; rt::str(a, v);"));
            CHECK(stored.contains("rt::ldr(a) & ~3u"));
        }
    }
    // stmia with write-back and the base in the list: the ARM7 stores the old base as the lowest
    // register (stmia r0!,{r0,r1}), the written-back one otherwise (stmia r1!,{r0,r1}).
    {
        qilin::arm::Image stm;
        for (const uint32_t w : {0xE8A00003u, 0xE8A10003u, 0xE1A0F00Eu})
            for (int k = 0; k < 4; ++k) stm.bytes.push_back(static_cast<uint8_t>(w >> (8 * k)));
        qilin::arm::ArmLifter stm_lifter(stm);
        stm_lifter.run();
        CHECK(stm_lifter.functions().contains(0x00));
        if (stm_lifter.functions().contains(0x00)) {
            const std::string stored = stm_lifter.emit(stm_lifter.functions().at(0x00));
            CHECK(stored.contains("rt::str(a, c.r[0]); a += 4; rt::str(a, c.r[1]); a += 4; c.r[0] = base + 8;"));
            CHECK(stored.contains("rt::str(a, c.r[0]); a += 4; rt::str(a, base + 8); a += 4; c.r[1] = base + 8;"));
        }
    }
    // The cycle budget's counts: each straight run is counted once at its start, a run ending at
    // a label (the loop's head, after its poll) or after a branch, taken or not.
    {
        qilin::arm::Image loop;
        const uint32_t loop_words[] = {0xEA000006u, 0xE1A0F00Eu, 0xE1A0F00Eu, 0xE1A0F00Eu, 0xE1A0F00Eu, 0xE1A0F00Eu,
                                       0xE1A0F00Eu, 0xE1A0F00Eu,
                                       0xE3A00004u,  // 20 mov r0, #4
                                       0xE2500001u,  // 24 subs r0, r0, #1 (the loop's head)
                                       0xE1A00000u,  // 28 nop
                                       0x1AFFFFFCu,  // 2c bne 0x24
                                       0xE1A00000u,  // 30 nop
                                       0xE1A0F00Eu}; // 34 mov pc, lr
        for (const uint32_t w : loop_words)
            for (int k = 0; k < 4; ++k) loop.bytes.push_back(static_cast<uint8_t>(w >> (8 * k)));
        qilin::arm::ArmLifter loop_lifter(loop);
        loop_lifter.run();
        std::string looped;
        for (const auto& [start, fn] : loop_lifter.functions())
            if (fn.insns.contains(0x24)) looped = loop_lifter.emit(fn);
        CHECK(looped.contains("L_000024:\n    QILIN_ARM_POLL();\n    QILIN_ARM_CYCLES(3);\n"));
        CHECK(looped.contains("QILIN_ARM_CYCLES(2);\n    {"));  // 30-34, after the bne
        size_t counts = 0;
        for (size_t at = looped.find("QILIN_ARM_CYCLES("); at != std::string::npos; at = looped.find("QILIN_ARM_CYCLES(", at + 1)) ++counts;
        CHECK(counts == 3 || counts == 4);  // with the function's b 0x20 inside it, or 0x20 its own start
    }
}

// The font served in place of the boot ROM's: the scaling, and the layout the game's library reads.
void test_romfont() {
    namespace rf = shinobi::romfont;
    // A single pixel: a 3x3 block at three times the size, which halves to (0,0), (1,0) and (0,1)
    // (two or more of their four pixels set) but not (1,1) (one).
    std::vector<uint8_t> dot(8 * 16, 0);
    dot[0] = 1;
    const std::vector<uint8_t> s = rf::scale_glyph(dot, 8);
    CHECK(s.size() == 12 * 24);
    CHECK(s[0] == 1 && s[1] == 1 && s[12] == 1 && s[13] == 0 && s[2] == 0 && s[24] == 0);
    // A vertical stroke stays one solid column band, all 24 rows.
    std::vector<uint8_t> bar(16 * 16, 0);
    for (int y = 0; y < 16; ++y) bar[size_t(y) * 16 + 8] = 1;
    const std::vector<uint8_t> b = rf::scale_glyph(bar, 16);
    bool solid = true;
    for (int y = 0; y < 24; ++y) solid &= b[size_t(y) * 24 + 12] == 1 && b[size_t(y) * 24 + 2] == 0;
    CHECK(b.size() == 24 * 24 && solid);
    const std::vector<uint8_t>& f = rf::image();
    CHECK(f.size() == rf::kGlyphBytes && rf::kWideStart == 0x2880u);
    const auto blank = [&](uint32_t at, uint32_t n) {
        for (uint32_t i = 0; i < n; ++i)
            if (f[at + i]) return false;
        return true;
    };
    CHECK(blank(0, rf::kNarrowBytes));                                         // ' '
    CHECK(!blank(('A' - 32) * rf::kNarrowBytes, rf::kNarrowBytes));            // 'A'
    CHECK(blank(rf::kWideStart, rf::kWideBytes));                              // JIS 0x2121, the ideographic space
    CHECK(!blank(rf::kWideStart + 203 * rf::kWideBytes, rf::kWideBytes));      // JIS 0x2330, full-width 0 (the game's 203)
    CHECK(!blank(rf::kWideStart + 658 * rf::kWideBytes, rf::kWideBytes));      // JIS 0x3021, the first kanji
    CHECK(blank(rf::kWideStart + (7 * 94 - 1) * rf::kWideBytes, rf::kWideBytes));  // row 7's unassigned end
}

void test_folder_drive() {
    namespace fs = std::filesystem;
    // Named for the program, as the other tests' folders are: under one fixed name, 18 Wheeler's
    // tests (the same file) run at the same time removed this one's folder under it.
    const fs::path dir = fs::temp_directory_path() / (std::string("qilin_") + rt::app_name() + "_folder_drive_test");
    fs::remove_all(dir);
    fs::create_directories(dir / "sub");
    const auto write = [](const fs::path& p, const std::string& text) { std::ofstream(p, std::ios::binary) << text; };
    write(dir / "IP.BIN", std::string(32768, 'I'));
    write(dir / "a.bin", "hello");
    write(dir / "sub" / "b.txt", std::string(3000, 'b'));
    std::string why;
    CHECK(shinobi::Drive::of_folder(dir, why) == nullptr);  // no disc.json: the disc's sectors unknown
    write(dir / "disc.json", R"({"files": [{"path": "A.BIN", "sector": 50000, "size": 4},
        {"path": "SUB/B.TXT", "sector": 50010, "size": 3000}]})");
    CHECK(shinobi::Drive::of_folder(dir, why) == nullptr);  // A.BIN's size differs
    write(dir / "disc.json", R"({"files": [{"path": "A.BIN", "sector": 50000, "size": 5},
        {"path": "SUB/B.TXT", "sector": 50010, "size": 3000}]})");
    const std::string good_layout = R"({"files": [{"path":"A.BIN","sector":50000,"size":5},
        {"path":"SUB/B.TXT","sector":50010,"size":3000}]})";
    const std::vector<std::string> bad_layouts = {
        R"({"files":[],"other":{"path":"A.BIN","sector":50000,"size":5}})",
        R"({"files":[{"path":"A.BIN","sector":50000.5,"size":5}]})",
        good_layout + " trailing text",
        R"({"files":[{"path":"A.BIN","sector":"oops","size":5}]})",
        R"({"files":[{"path":"A.BIN","sector":4295017296,"size":5}]})",
        R"({"files":[{"path":"A.BIN","sector":-1,"size":5}]})",
        R"({"files":[{"path":"A.BIN","size":5},{"path":"SUB/B.TXT","sector":50010,"size":3000}]})",
        R"({"files":[{"path":"A.BIN","sector":50000,"size":5},{"path":"A.BIN","sector":50001,"size":5}]})",
        R"({"files":[{"path":"A.BIN","sector":50000,"size":5},{"path":"SUB/B.TXT","sector":50000,"size":3000}]})",
        R"({"files":[{"path":"A.BIN","sector":50000,"size":5},{"path":"SUB/B.TXT","sector":4294967295,"size":3000}]})",
        R"({"files":[{"path":"A.BIN","sector":50000xyz,"size":5}]})"
    };
    for (const auto& bad : bad_layouts) {
        write(dir / "disc.json", bad);
        CHECK(shinobi::Drive::of_folder(dir, why) == nullptr);
        CHECK(!why.empty());
    }
    write(dir / "disc.json", "\xEF\xBB\xBF" + good_layout);
    write(dir / "IP.BIN", std::string(32769, 'I'));
    CHECK(shinobi::Drive::of_folder(dir, why) == nullptr && why.find("32 KB") != std::string::npos);
    write(dir / "IP.BIN", std::string(32768, 'I'));
    auto drive = shinobi::Drive::of_folder(dir, why);
    CHECK(drive != nullptr);
    if (!drive) return;
    uint8_t s[2048];
    CHECK(drive->read(45000, s) && s[0] == 'I');
    CHECK(drive->read(45016, s) && s[0] == 1 && std::memcmp(s + 1, "CD001", 5) == 0);
    std::array<uint8_t, 4096> batch{};
    CHECK(drive->read_many(45016, 2, batch.data()));
    CHECK(std::equal(batch.begin(), batch.begin() + 2048, s));
    std::array<uint8_t, 2048> terminator{};
    CHECK(drive->read(45017, terminator.data()) && std::equal(batch.begin() + 2048, batch.end(), terminator.begin()));
    const auto le = [](const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; };
    const uint32_t root = le(s + 156 + 2);
    // The root: ".", "..", A.BIN;1, SUB.
    std::map<std::string, std::pair<uint32_t, uint32_t>> names;
    const auto list = [&](uint32_t sector) {
        names.clear();
        uint8_t d[2048];
        CHECK(drive->read(sector, d));
        for (size_t at = 0; at < 2048 && d[at];) {
            names[std::string(reinterpret_cast<const char*>(d + at + 33), d[at + 32])] = {le(d + at + 2), le(d + at + 10)};
            at += d[at];
        }
    };
    list(root);
    CHECK(names.size() == 4 && names.contains("A.BIN;1") && names.contains("SUB") && !names.contains("IP.BIN;1"));
    CHECK(names["A.BIN;1"].second == 5 && names["A.BIN;1"].first == 50000);
    CHECK(drive->read(names["A.BIN;1"].first, s) && std::memcmp(s, "hello", 5) == 0 && s[5] == 0);
    list(names["SUB"].first);
    CHECK(names.contains("B.TXT;1") && names["B.TXT;1"].second == 3000 && names["B.TXT;1"].first == 50010);
    CHECK(drive->read(names["B.TXT;1"].first + 1, s) && s[951] == 'b' && s[952] == 0);
    std::vector<uint8_t> mixed(12 * 2048, 0xA5), expected(mixed.size());
    std::memcpy(expected.data(), "hello", 5);
    std::fill_n(expected.begin() + 10 * 2048, 3000, uint8_t{'b'});
    CHECK(drive->read_many(50000, 12, mixed.data()) && mixed == expected);
    CHECK(!drive->read_many(50011, 2, mixed.data()) && mixed == expected);
    CHECK(!drive->read(44999, s));
    drive.reset();
    const auto unicode_name = fs::path(u8"édit{a}.bin");
    write(dir / "sub" / unicode_name, "extra");
    write(dir / "disc.json", R"({"files": [{"path":"A.BIN","sector":50000,"size":5},
        {"path":"SUB/B.TXT","sector":50010,"size":3000},{"path":"sub/\u00e9dit{a}.bin","sector":50012,"size":5}]})");
    drive = shinobi::Drive::of_folder(dir, why);
    CHECK(drive && drive->read(50012, s) && std::memcmp(s, "extra", 5) == 0);
    drive.reset();
    fs::remove(dir / "sub" / unicode_name);
    write(dir / "disc.json", good_layout);
    for (unsigned i = 0; i < 200; ++i) fs::create_directories(dir / ("directory_" + std::to_string(i)));
    drive = shinobi::Drive::of_folder(dir, why);
    CHECK(drive != nullptr);
    if (drive) {
        CHECK(drive->read(45016, s));
        const uint32_t bytes = le(s + 132), little = le(s + 140);
        const uint32_t big = uint32_t(s[148]) << 24 | uint32_t(s[149]) << 16 | uint32_t(s[150]) << 8 | s[151];
        const uint32_t sectors = (bytes + 2047) / 2048;
        CHECK(sectors > 1 && big == little + sectors && le(s + 158) == big + sectors);
        std::array<uint8_t, 2064> guarded;
        for (uint32_t k = 0; k < sectors * 2; ++k) {
            guarded.fill(0xA5);
            CHECK(drive->read(little + k, guarded.data()));
            CHECK(std::all_of(guarded.begin() + 2048, guarded.end(), [](uint8_t v) { return v == 0xA5; }));
        }
    }
    drive.reset();
#if !defined(_WIN32)
    // Windows' legacy host path limit may reject this fixture first.
    const auto long_name = dir / std::string(222, 'N');
    write(long_name, "x");
    CHECK(shinobi::Drive::of_folder(dir, why) == nullptr && why.find("too long") != std::string::npos);
    fs::remove(long_name);
#endif
    // IP.BIN and the layout are found in any case, as the game's files are: a copy made on a
    // system that changes names' case is the same disc on a case-sensitive file system too.
    fs::remove(dir / "IP.BIN");
    fs::remove(dir / "disc.json");
    write(dir / "ip.bin", std::string(32768, 'i'));
    write(dir / "DISC.JSON", good_layout);
    drive = shinobi::Drive::of_folder(dir, why);
    CHECK(drive != nullptr);
    CHECK(drive && drive->read(45000, s) && s[0] == 'i');
    drive.reset();
    fs::remove(dir / "DISC.JSON");
    const fs::path outer = dir.parent_path() / (std::string("qilin_") + rt::app_name() + "_folder_drive_test_outer");
    fs::remove_all(outer);
    fs::create_directories(outer);
    fs::rename(dir, outer / "disc");
    write(outer / "Disc.Json", good_layout);  // beside the folder, as qilin extract --out writes it
    drive = shinobi::Drive::of_folder(outer / "disc", why);
    CHECK(drive != nullptr);
    drive.reset();
    fs::remove_all(outer);
    fs::remove_all(dir);
}

void test_guest_threads() {
    using namespace threads;
    rt::g_guest_threads = true;
    rt::Context c{};
    c.r[15] = kSchedStack;
    try {
        scheduler(c, 5);
        CHECK(false);
    } catch (const rt::Stop& e) {
        // The task ended by returning from its entry function: the scheduler hears of it.
        CHECK(e.kind == rt::Stop::BadReturn && e.value == 0x8C000700u);
    }
    CHECK((log == std::vector<int>{101, 1, 102, 2, 103, 3, 104}));
    // A task left suspended, then one started on its stack: the first ends (its frames unwound).
    log.clear();
    task_buf = {kTask, kTaskStack};
    c.r[15] = kSchedStack;
    scheduler(c, 1);
    CHECK((log == std::vector<int>{101, 1}));
    log.clear();
    task_buf = {kTask, kTaskStack};
    c.r[15] = kSchedStack;
    scheduler(c, 2);
    CHECK((log == std::vector<int>{101, 1, 102, 2}));
    // A program restart: every suspended task ends, and the next start is like the first.
    rt::end_guest_threads();
    log.clear();
    task_buf = {kTask, kTaskStack};
    c.r[15] = kSchedStack;
    scheduler(c, 1);
    CHECK((log == std::vector<int>{101, 1}));
    rt::end_guest_threads();
    rt::g_guest_threads = false;
}

// A stop's backtrace on a guest thread, whose stack is above the main thread's top: its return
// addresses are shown (the walk went from r15 up to the main stack's top, so it showed none).
void test_backtrace_task_stack() {
    rt::GuestMemory memory;
    CHECK(memory.ok());
    if (!memory.ok()) return;
    uint8_t* const saved = rt::g_mem;
    rt::g_mem = memory.base();
    constexpr uint32_t kCall = threads::kTask + 0x10, kSp = 0x8C400000u;
    rt::st16(kCall, 0x410Bu);                    // jsr @r1: the call before the return address
    rt::st32(kSp + 8, kCall + 4);                // the return address the callee pushed
    rt::Context c{};
    c.r[15] = kSp;
    const std::filesystem::path at = std::filesystem::temp_directory_path() / (std::string("qilin_") + rt::app_name() + "_backtrace.txt");
    std::FILE* f = qilin::open_utf8(qilin::utf8_path(at), "w+");
    CHECK(f != nullptr);
    if (f) {
        rt::backtrace(f, c, 0x8C00F400u);
        std::rewind(f);
        char text[512] = {};
        const size_t n = std::fread(text, 1, sizeof text - 1, f);
        std::fclose(f);
        CHECK(std::string_view(text, n).contains("8C400008: 8C000414 (in fn_8C000400)"));
    }
    std::error_code ec;
    std::filesystem::remove(at, ec);
    rt::g_mem = saved;
}

}  // namespace

// The tables `qilin lift` generates, for dispatch.cpp: the task, and the setjmp sites.
namespace qilin::rt {
extern const FnEntry g_functions[] = {{threads::kTask, threads::task, false, false}};
extern const size_t g_function_count = 1;
extern const char g_lifted_sha256[] = "";
extern const JumpSiteEntry g_jump_sites[] = {{jumps::kSite, nullptr}, {threads::kYield, nullptr}, {threads::kSched, nullptr}};
extern const size_t g_jump_site_count = 3;
}  // namespace qilin::rt

void test_rtc() {
    namespace rt = qilin::rt;
    constexpr uint32_t base = 0xA0710000u;
    shinobi::map_rtc();
    const auto read_time = [&] {
        for (;;) {
            const uint32_t high = rt::bus_read(base, 4), low = rt::bus_read(base + 4, 4);
            if (rt::bus_read(base, 4) == high) return high << 16 | low;
        }
    };
    const auto near = [&](uint32_t expected) { CHECK(read_time() - expected <= 1u); };
    // Use zones on both sides of UTC. Restore the process's timezone before
    // the other tests run.
    const char* old_tz = std::getenv("TZ");
    const bool had_tz = old_tz != nullptr;
    const std::string saved_tz = old_tz ? old_tz : "";
    const auto zone = [](const char* value) {
#ifdef _WIN32
        _putenv_s("TZ", value ? value : "");
        _tzset();
#else
        if (value) setenv("TZ", value, 1);
        else unsetenv("TZ");
        tzset();
#endif
    };
    for (const auto& [name, offset] : {std::pair{"EST5", -5 * 3600}, {"JST-9", 9 * 3600}}) {
        zone(name);
        near(static_cast<uint32_t>(std::time(nullptr) + 631152000 + offset));
    }
    zone(had_tz ? saved_tz.c_str() : nullptr);
    const uint32_t original = read_time();
    CHECK(rt::bus_read(base + 8, 4) == 0);
    rt::bus_write(base + 8, 2, 4);  // only bit 0 enables writes
    rt::bus_write(base, 0, 4);
    rt::bus_write(base + 4, 0, 4);
    near(original);  // disabled writes do nothing

    const auto set_time = [&](uint32_t value, bool low_first) {
        rt::bus_write(base + 8, 1, 4);
        if (low_first) rt::bus_write(base + 4, value & 0xFFFFu, 4);
        rt::bus_write(base, value >> 16, 4);
        if (!low_first) rt::bus_write(base + 4, value & 0xFFFFu, 4);
        near(value);
    };
    set_time(0x90001234u, true);  // the game's low-then-high sequence
    set_time(0x90005678u, true);  // another adjustment, same high half
    set_time(0x90015678u, true);  // cross a high-half boundary
    set_time(0x80002345u, false); // high-then-low works too
    rt::bus_write(base, 0xFFFF8000u, 4);
    rt::bus_write(base + 4, 0xFFFF2345u, 4);
    near(0x80002345u);  // only the low 16 bits of each register are used
    set_time(original, true);
    rt::bus_write(base + 8, 0, 4);
    rt::unmap_all();
}

void test_tlb_arrays() {
    namespace rt = qilin::rt;
    shinobi::map_onchip();
    constexpr uint32_t pteh = 0xFF000000u, ptel = 0xFF000004u, ptea = 0xFF000034u;
    constexpr uint32_t mmucr = 0xFF000010u;
    constexpr uint32_t page = 0x0C10400Du, data = 0x0C2081F4u;
    constexpr uint32_t address = 0xF6001700u, low = 0xF7001700u, assist = 0xF7801700u;
    rt::bus_write(pteh, page, 4);
    rt::bus_write(ptel, data, 4);
    rt::bus_write(ptea, 7, 4);
    rt::bus_write(mmucr, 23u << 10, 4);
    rt::Context c{};
    c.sr = 0;
    bool stopped = false;
    try {
        rt::ldtlb(c, 0x8C000100u);
    } catch (const rt::Stop& stop) {
        stopped = stop.kind == rt::Stop::Unsupported && stop.pc == 0x8C000100u;
    }
    CHECK(stopped && rt::bus_read(low, 4) == 0);
    c.sr = 0x40000000u;
    rt::ldtlb(c, 0x8C000100u);
    CHECK(rt::bus_read(address, 4) == (page | 0x300u));
    CHECK(rt::bus_read(low, 4) == data);
    CHECK(rt::bus_read(assist, 4) == 7);
    CHECK(rt::bus_read(0xF7001800u, 4) == 0);
    rt::bus_write(address, page, 4);
    CHECK(rt::bus_read(low, 4) == (data & ~0x104u));
    rt::bus_write(low, data, 4);
    rt::bus_write(0xF3000200u, 0x0C009190u, 4);
    CHECK(rt::bus_read(0xF2000200u, 4) == 0x100u);
    rt::bus_write(mmucr, (23u << 10) | 4u, 4);
    CHECK(rt::bus_read(mmucr, 4) == 23u << 10);
    CHECK(rt::bus_read(low, 4) == (data & ~0x100u));
    CHECK(rt::bus_read(0xF2000200u, 4) == 0);
    rt::g_load_tlb = nullptr;
    rt::unmap_all();
}

// A store queue sent by pref: to the address QACR0/1 give, through a device that takes words; a
// device's own stop there names the pref's instruction (release builds note no instruction).
void test_store_queue() {
    namespace rt = qilin::rt;
    static uint32_t words[8];
    rt::unmap_all();
    rt::map({0x10000000u, 0x10800000u, "test FIFO", nullptr, [](uint32_t a, uint32_t v, unsigned) {
                 if (a == 0x1000001Cu) throw rt::Stop{rt::Stop::Unsupported, 0, v};
                 words[(a >> 2) & 7] = v;
             }});
    rt::bus_write(0xFF000038u, 0x10u, 4);  // QACR0: area 4
    CHECK(rt::store_queue_target(0xE0001040u) == 0x10001040u && rt::store_queue_target(0xE0001060u) == 0x00001060u);
    for (uint32_t k = 0; k < 8; ++k) rt::bus_write(0xE0000000u + 4 * k, k + 1, 4);
    bool named = false;
    try {
        rt::bus_flush_store_queue(0xE0000000u, 0x8C012344u);
    } catch (const rt::Stop& s) {
        named = s.pc == 0x8C012344u && s.value == 8;
    }
    CHECK(named && words[0] == 1 && words[6] == 7);
    rt::bus_write(0xFF000038u, 0, 4);
    rt::unmap_all();
}

void test_interrupt_unblock() {
    namespace rt = qilin::rt;
    rt::Context c{};
    c.sr = rt::kSrMd | rt::kSrBl;
    rt::g_irq_waiting = true;
    rt::g_irq_pending.store(false);
    rt::set_sr(c, rt::kSrMd, 0x8C000100u);
    CHECK(rt::g_irq_pending.load());
    rt::g_irq_waiting = false;
    rt::g_irq_pending.store(false);
}

// A wait loop sleeps only if no interrupt was let in since it last looked: what one changed after the look is seen at once.
void test_idle_after_interrupt() {
    namespace rt = qilin::rt;
    static unsigned slept;
    slept = 0;
    rt::Context c{};
    rt::g_irq_pending.store(false);
    rt::g_idle_seen = rt::g_irq_served;
    rt::g_sleep_idle = [] { ++slept, rt::g_irq_pending.store(true); };
    QILIN_IDLE(c.r[15]);
    CHECK(slept == 1 && !rt::g_irq_pending.load());
    QILIN_IDLE(c.r[15]);
    CHECK(slept == 2);
    rt::poll_irq(c, c.r[15]);  // by something the loop calls
    QILIN_IDLE(c.r[15]);
    CHECK(slept == 2);
    QILIN_IDLE(c.r[15]);
    CHECK(slept == 3);
    rt::g_sleep_idle = nullptr;
}

// ldtlb: privileged, and done by the port's hook (rt::g_load_tlb); with none, it stops.
void test_ldtlb_hook() {
    namespace rt = qilin::rt;
    static int loads = 0;
    rt::Context c{};
    const auto stops = [&] {
        try {
            rt::ldtlb(c, 0x8C000100u);
        } catch (const rt::Stop& stop) {
            return stop.kind == rt::Stop::Unsupported && stop.pc == 0x8C000100u;
        }
        return false;
    };
    c.sr = rt::kSrMd;
    CHECK(stops());  // no hook
    rt::g_load_tlb = [] { ++loads; };
    c.sr = 0;
    CHECK(stops() && loads == 0);  // user mode
    c.sr = rt::kSrMd;
    rt::ldtlb(c, 0x8C000100u);
    CHECK(loads == 1);
    rt::g_load_tlb = nullptr;
}

// The boot ROM's GD-ROM calls (shinobi/src/bios.cpp) on the synthetic disc: a stream through
// calls 1, 6 and 7 with one DMA end a piece; a zero-byte piece and one past the end failing; a
// stream ended by a new one still answered; a DMA read; the high-density area's table of
// contents; an older request still answered; restart_bios forgetting every request; and a read
// that fails, for a request and for a stream, done once the port's help made it possible.
void test_gdrom_calls() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / (std::string("qilin_") + rt::app_name() + "_gdrom_calls");
    fs::remove_all(dir);
    fs::create_directories(dir);
    SyntheticDisc s;
    write_file(dir / "disc (Track 1).bin", raw_track(nullptr, 0, 4));
    write_file(dir / "disc (Track 2).bin", std::vector<uint8_t>(size_t(6) * 2352, 0x11));
    write_file(dir / "disc (Track 3).bin", raw_track(s.at(45000), 45000, SyntheticDisc::kTrack3Sectors));
    write_file(dir / "disc (Track 4).bin", std::vector<uint8_t>(size_t(SyntheticDisc::kTrack4Sectors) * 2352, 0x22));
    write_file(dir / "disc (Track 5).bin", raw_track(s.at(45050), 45050, SyntheticDisc::kTrack5Sectors));
    write_file(dir / "disc.cue", kCue);
    auto image = GdRom::open(dir / "disc.cue");
    CHECK(image.has_value());
    rt::GuestMemory memory;
    CHECK(memory.ok());
    if (!image || !memory.ok()) return;
    auto drive = shinobi::Drive::of_image(std::move(*image));
    uint8_t* const saved = rt::g_mem;
    rt::g_mem = memory.base();
    shinobi::install_bios(*drive);
    static unsigned events = 0;
    events = 0;
    shinobi::set_bus_event([](rt::Context&, uint32_t event) {
        if (event == 0xA40u) ++events;
    });
    constexpr uint32_t kParams = 0x8C100000u, kStatus = 0x8C100100u, kBuffer = 0x8C110000u;
    const auto call = [](uint32_t n, uint32_t r4, uint32_t r5) {
        rt::Context c;
        c.r[4] = r4, c.r[5] = r5, c.r[6] = 0, c.r[7] = n;
        rt::call_guest(c, rt::ld32(0x8C0000BCu));  // through the vector, as the game calls it
        return c.r[0];
    };
    const auto stops = [&](uint32_t n, uint32_t r4, uint32_t r5) {
        try {
            call(n, r4, r5);
        } catch (const rt::Stop&) {
            return true;
        }
        return false;
    };
    constexpr uint32_t kFailed = 0xFFFFFFFFu;
    {
        const fs::path track = dir / "disc (Track 3).bin", away = dir / "away.bin";
        // Another disc in the track's place (its program differs) is refused, and let go: it can be taken away again, and
        // what is read then is the right one's.
        const GdFile program{"PROGRAM.BIN", 45020, 3 * 2048};
        const std::string sha = sha256_hex({s.at(45020), program.size});
        CHECK(shinobi::same_disc(*drive, program, sha));
        const auto read_one = [&](uint32_t sector) {
            rt::st32(kParams, sector + 150), rt::st32(kParams + 4, 1), rt::st32(kParams + 8, kBuffer), rt::st32(kParams + 12, 0);
            return call(1, call(0, 16, kParams), kStatus) == 2 && std::memcmp(rt::g_mem + kBuffer, s.at(sector), 2048) == 0;
        };
        CHECK(read_one(45050));  // (track 5: the drive closes track 3's file, which Windows wouldn't rename)
        const fs::path other = dir / "other.bin";
        SyntheticDisc another;
        another.at(45021)[7] ^= 1;
        write_file(other, raw_track(another.at(45000), 45000, SyntheticDisc::kTrack3Sectors));
        std::error_code ec;
        fs::rename(track, away, ec);
        CHECK(!ec);
        shinobi::set_disc_help({{}, [&](const std::function<bool()>& one) {
                                    const auto right = [&] { return one() && shinobi::same_disc(*drive, program, sha); };
                                    std::error_code swap;
                                    fs::rename(other, track, swap);
                                    CHECK(!swap && !right() && !right());
                                    fs::rename(track, other, swap);
                                    CHECK(!swap);
                                    fs::rename(away, track, swap);
                                    CHECK(!swap);
                                    return right();
                                }});
        CHECK(read_one(45021) && read_one(45050));
        shinobi::set_disc_help({});
    }
    // The track's file gone while the game reads it (a drive unplugged): the port's help brings it
    // back and the read is done after all. (Track 5's file is the one open: Windows renames none that is.)
    {
        const fs::path track = dir / "disc (Track 3).bin", away = dir / "away.bin";
        unsigned firsts = 0, helped = 0;
        shinobi::set_disc_help({[&](const std::function<bool()>& one) { return ++firsts, one(); },
                                [&](const std::function<bool()>& one) {
                                    ++helped;
                                    CHECK(!one());  // still away
                                    std::error_code ec;
                                    fs::rename(away, track, ec);
                                    CHECK(!ec);
                                    return one();
                                }});
        std::error_code ec;
        fs::rename(track, away, ec);
        CHECK(!ec);
        std::memset(rt::g_mem + kBuffer, 0, 4096);
        rt::st32(kParams, 45001 + 150), rt::st32(kParams + 4, 2), rt::st32(kParams + 8, kBuffer), rt::st32(kParams + 12, 0);
        const uint32_t helped_read = call(0, 16, kParams);
        CHECK(firsts == 1 && helped == 1 && std::memcmp(rt::g_mem + kBuffer, s.at(45001), 4096) == 0);
        CHECK(call(1, helped_read, kStatus) == 2 && rt::ld32(kStatus + 8) == 4096);
        // A stream's piece. (A sector of track 5 first: the drive closes track 3's file.)
        rt::st32(kParams, 45050 + 150), rt::st32(kParams + 4, 1);
        call(0, 16, kParams);
        CHECK(firsts == 2 && helped == 1);
        fs::rename(track, away, ec);
        CHECK(!ec);
        rt::st32(kParams, 45002 + 150), rt::st32(kParams + 4, 1);
        const uint32_t stream = call(0, 28, kParams);
        rt::st32(kParams, kBuffer), rt::st32(kParams + 4, 2048);
        CHECK(call(6, stream, kParams) == 0 && firsts == 3 && helped == 2);
        CHECK(std::memcmp(rt::g_mem + kBuffer, s.at(45002), 2048) == 0);
        CHECK(call(1, stream, kStatus) == 2 && rt::ld32(kStatus + 8) == 2048);
        shinobi::set_disc_help({});
        shinobi::restart_bios();
        events = 0;
    }
    // A stream of three sectors from 45000 (frame address + 150).
    rt::st32(kParams, 45000 + 150), rt::st32(kParams + 4, 3);
    const uint32_t id = call(0, 28, kParams);
    CHECK(id != 0 && call(1, id, kStatus) == 3);  // opened, not yet asked about
    rt::st32(kParams, kBuffer), rt::st32(kParams + 4, 4096);
    CHECK(call(6, id, kParams) == 0 && events == 1);
    CHECK(std::memcmp(rt::g_mem + kBuffer, s.at(45000), 4096) == 0);
    CHECK(call(7, id, kStatus) == 0 && rt::ld32(kStatus) == 2048);
    CHECK(call(1, id, kStatus) == 1 && rt::ld32(kStatus + 8) == 4096);  // in progress
    rt::st32(kParams + 4, 0);
    CHECK(call(6, id, kParams) == kFailed && events == 1);  // nothing asked for: no DMA end
    rt::st32(kParams + 4, 4096);
    CHECK(call(6, id, kParams) == kFailed && events == 1);  // more than is left
    // A new stream ends this one; calls naming the old one are answered as for an ended stream.
    rt::st32(kParams, 45003 + 150), rt::st32(kParams + 4, 1);
    const uint32_t next = call(0, 28, kParams);
    CHECK(next != id);
    rt::st32(kParams, kBuffer), rt::st32(kParams + 4, 2048);
    CHECK(call(6, id, kParams) == kFailed);
    CHECK(call(7, id, kStatus) == 0 && rt::ld32(kStatus) == 0);
    CHECK(call(1, id, kStatus) == 2 && rt::ld32(kStatus + 8) == 4096);
    CHECK(call(6, next, kParams) == 0 && events == 2 && std::memcmp(rt::g_mem + kBuffer, s.at(45003), 2048) == 0);
    CHECK(call(1, next, kStatus) == 2 && rt::ld32(kStatus + 8) == 2048);
    // A DMA read: done as sent, its end raised, its bytes reported.
    rt::st32(kParams, 45001 + 150), rt::st32(kParams + 4, 2), rt::st32(kParams + 8, kBuffer), rt::st32(kParams + 12, 0);
    const uint32_t read = call(0, 17, kParams);
    CHECK(events == 3 && std::memcmp(rt::g_mem + kBuffer, s.at(45001), 4096) == 0);
    CHECK(call(1, read, kStatus) == 2 && rt::ld32(kStatus + 8) == 4096);
    // The game's handler reports the end (call 5), which acknowledges the event, once a call.
    static uint32_t cleared = 0, acknowledged = 0;
    cleared = acknowledged = 0;
    rt::map({0x005F6900u, 0x005F6904u, "the system bus's status", nullptr, [](uint32_t, uint32_t v, unsigned) { cleared |= v, ++acknowledged; }});
    CHECK(call(5, 0, 0) == 0 && cleared == 1u << 14 && acknowledged == 1);
    // The high-density area's table of contents: each track's control, adr 1 and frame address;
    // the first and last tracks; the lead-out.
    rt::st32(kParams, 1), rt::st32(kParams + 4, kBuffer);
    call(0, 19, kParams);
    using shinobi::DriveTrack;
    const DriveTrack* first = nullptr;
    const DriveTrack* last = nullptr;
    const auto tracks = drive->tracks();
    for (const DriveTrack& t : tracks) {
        const uint32_t want = t.high_density ? (t.data ? 0x41000000u : 0x01000000u) | (t.start + 150) : 0xFFFFFFFFu;
        CHECK(rt::ld32(kBuffer + 4 * (t.number - 1)) == want);
        if (t.high_density && !first) first = &t;
        if (t.high_density) last = &t;
    }
    CHECK(first && last && rt::ld32(kBuffer + 4 * 99) == (0x41000000u | first->number << 16));
    CHECK(last && rt::ld32(kBuffer + 4 * 100) == (0x41000000u | last->number << 16));
    CHECK(last && rt::ld32(kBuffer + 4 * 101) == (0x41000000u | (last->end() + 150)));
    // The read is still known after a later request; one never sent isn't.
    CHECK(call(1, read, kStatus) == 2 && rt::ld32(kStatus + 8) == 4096);
    CHECK(call(1, read + 1000, kStatus) == 0 && rt::ld32(kStatus + 8) == 0);
    // Nor is one sent long ago "no such request": the game would wait for its end for ever.
    for (int k = 0; k < 40; ++k) call(0, 24, 0);
    CHECK(call(1, read, kStatus) == 2);
    // A program start: no request, stream or DMA end carries over.
    shinobi::restart_bios();
    CHECK(stops(7, next, kStatus) && call(1, read, kStatus) == 0 && rt::ld32(kStatus + 8) == 0);
    shinobi::set_bus_event(nullptr);
    rt::unmap_all();
    rt::g_mem = saved;
    drive.reset();
    fs::remove_all(dir);
}

// What only this game's port has: <game>/src/game_tests.inc, which gives test_game.
#include "game_tests.inc"

int main() {
    test_store_queue();
    test_tlb_arrays();
    test_interrupt_unblock();
    test_idle_after_interrupt();
    test_ldtlb_hook();
    test_rtc();
    test_sha256();
    test_decoder();
    test_ip_bin();
    test_boot_file();
    test_find_setjmp();
    test_cfg();
    test_lifter();
    test_floating_point();
    test_lifter_floating_point();
    test_gdrom();
    test_identify();
    test_gdrom_calls();
    test_nonlocal_return();
    test_guest_threads();
    test_backtrace_task_stack();
    test_folder_drive();
    test_transfer_ranges();
    test_game();
    test_arm_decoder();
    test_arm_lifter_jumps();
    test_romfont();
    if (failures) {
        std::println(stderr, "{} check(s) failed", failures);
        return 1;
    }
    std::println("all tests passed");
    return 0;
}
