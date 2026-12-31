#include "bootfile.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <stdexcept>
#include <system_error>

#include "path.hpp"
#include "sha256.hpp"

namespace qilin {

namespace {

std::unexpected<std::string> fail(std::string message) { return std::unexpected(std::move(message)); }

// For messages: "0x8C010000" (Toy Commander--QilinRecomp's).
std::string hex32(uint32_t v) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string s = "0x";
    for (int shift = 28; shift >= 0; shift -= 4) s += kHex[(v >> shift) & 15];
    return s;
}

// A fixed-width field: printable ASCII only, trailing spaces removed.
std::expected<std::string, std::string> field(std::span<const uint8_t> data, size_t offset, size_t size,
                                              std::string_view name) {
    std::string s(reinterpret_cast<const char*>(data.data()) + offset, size);
    for (char c : s)
        if (c < 0x20 || c > 0x7E) return fail("IP.BIN: the " + std::string(name) + " field isn't text");
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
}

}  // namespace

std::expected<IpBin, std::string> IpBin::parse(std::span<const uint8_t> data) {
    if (data.size() < 0x100) return fail("IP.BIN: shorter than its 256 bytes of meta information");
    IpBin ip;
    struct Slot {
        std::string IpBin::* member;
        size_t offset, size;
        std::string_view name;
    };
    static constexpr Slot kSlots[] = {
        {&IpBin::hardware_id, 0x00, 16, "hardware ID"},
        {&IpBin::maker_id, 0x10, 16, "maker ID"},
        {&IpBin::device_info, 0x20, 16, "device information"},
        {&IpBin::area_symbols, 0x30, 8, "area symbols"},
        {&IpBin::peripherals, 0x38, 8, "peripherals"},
        {&IpBin::product_number, 0x40, 10, "product number"},
        {&IpBin::version, 0x4A, 6, "version"},
        {&IpBin::release_date, 0x50, 16, "release date"},
        {&IpBin::boot_file, 0x60, 16, "boot file"},
        {&IpBin::publisher, 0x70, 16, "publisher"},
        {&IpBin::title, 0x80, 128, "title"},
    };
    for (const Slot& slot : kSlots) {
        auto text = field(data, slot.offset, slot.size, slot.name);
        if (!text) return std::unexpected(text.error());
        ip.*slot.member = std::move(*text);
    }
    if (ip.hardware_id != "SEGA SEGAKATANA")
        return fail("IP.BIN: the hardware ID is \"" + ip.hardware_id + "\", not \"SEGA SEGAKATANA\"");
    if (ip.boot_file.empty()) return fail("IP.BIN: no boot file named");

    uint32_t bits = 0;
    if (ip.peripherals.empty()) return fail("IP.BIN: the peripherals field is empty");
    for (char c : ip.peripherals) {
        unsigned digit;
        if (c >= '0' && c <= '9') digit = static_cast<unsigned>(c - '0');
        else if (c >= 'A' && c <= 'F') digit = static_cast<unsigned>(c - 'A') + 10;
        else if (c >= 'a' && c <= 'f') digit = static_cast<unsigned>(c - 'a') + 10;
        else return fail("IP.BIN: the peripherals field \"" + ip.peripherals + "\" isn't hexadecimal");
        bits = bits << 4 | digit;
    }
    ip.uses_windows_ce = bits & 1;
    ip.supports_vga = bits & 0x10;
    return ip;
}

std::optional<FoundDriver> find_sound_driver(std::span<const uint8_t> program) {
    const auto vector = [&](size_t at) {
        const uint32_t w = read_le32(program.data() + at);
        return (w & 0xFF000000u) == 0xEA000000u || (w & 0xFFFFF000u) == 0xE59FF000u;  // b, or ldr pc, [pc, #n]
    };
    for (const KnownBuild& b : known_builds()) {
        // (Under 8 bytes, the two vectors looked at would be read past the program's end.)
        if (b.sound_driver_size < 8 || b.sound_driver_sha256.empty() || b.sound_driver_size > program.size()) continue;
        for (size_t at = 0; at + b.sound_driver_size <= program.size(); at += 4) {
            if (!vector(at) || !vector(at + 4)) continue;
            if (sha256_hex(program.subspan(at, b.sound_driver_size)) == b.sound_driver_sha256)
                return FoundDriver{static_cast<uint32_t>(at), b.sound_driver_size, &b};
        }
    }
    return std::nullopt;
}

uint32_t find_setjmp(std::span<const uint8_t> program, uint32_t base) {
    const auto word = [&](size_t at) { return static_cast<uint32_t>(program[at] | program[at + 1] << 8); };
    uint32_t found = 0;
    for (size_t at = 0; at + 4 <= program.size(); at += 2) {
        if (word(at) != 0x24F2u) continue;  // mov.l r15,@r4
        uint32_t kept = 0;                  // r8 to r14, stored at @(4,r4) and up
        bool returns_to = false, pr = false;
        for (size_t k = 1; k < 64 && at + 2 * k + 4 <= program.size(); ++k) {
            const uint32_t w = word(at + 2 * k);
            if ((w & 0xFF00u) == 0x1400u) {  // mov.l Rm,@(disp,r4)
                const uint32_t m = (w >> 4) & 15u;
                if (m == 14 && pr) returns_to = true;
                else if (m >= 8 && m <= 14) kept |= 1u << m;
            } else if (w == 0x0E2Au) {  // sts pr,r14
                pr = true;
            } else if (w == 0x5E41u) {  // mov.l @(4,r4),r14
                pr = false;
            } else if (w == 0x000Bu) {  // rts; mov #0,r0
                if (kept == 0x7F00u && returns_to && word(at + 2 * k + 2) == 0xE000u) {
                    if (found) return 0;
                    found = base + static_cast<uint32_t>(at);
                }
                break;
            } else if ((w & 0xF000u) == 0xA000u || (w & 0xF000u) == 0xB000u || (w & 0xF900u) == 0x8900u || (w & 0xF0DFu) == 0x400Bu) {
                break;  // bra, bsr, a conditional branch, jsr or jmp: another routine
            }
        }
    }
    return found;
}

const KnownBuild* known_build(std::string_view sha256_hex) {
    for (const KnownBuild& b : known_builds())
        if (b.sha256 == sha256_hex) return &b;
    return nullptr;
}

std::string_view known_sha256(std::string_view file, std::string_view product) {
    for (const KnownBuild& b : known_builds())
        if (b.file == file && b.product_number == product) return b.sha256;
    throw std::logic_error("no known build for the supported disc's program");
}

std::expected<BootFile, std::string> BootFile::load(const std::filesystem::path& path) {
    const std::string shown = utf8_path(path);
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec) return fail("not a regular boot file: " + shown);
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return fail("cannot open " + shown);
    const std::streamoff size = f.tellg();
    if (size < 0) return fail("cannot measure " + shown);
    if (size == 0) return fail("not a boot file: empty");
    constexpr uint64_t room = uint64_t(kRamBase) + kRamSize - kBootFileAddress;
    if (static_cast<uint64_t>(size) > room) return fail("not a boot file: larger than the available Dreamcast RAM");
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    f.seekg(0);
    f.read(reinterpret_cast<char*>(bytes.data()), size);
    if (!f) return fail("cannot read the complete boot file: " + shown);
    if (f.peek() != std::char_traits<char>::eof() || f.bad()) return fail("boot file changed while being read: " + shown);
    return parse(bytes);
}

std::expected<BootFile, std::string> BootFile::parse(std::span<const uint8_t> file) {
    if (file.empty()) return fail("not a boot file: empty");
    if (file.size() > kRamSize - (kBootFileAddress - kRamBase))
        return fail("not a boot file: it doesn't fit in the Dreamcast's RAM above 0x8C010000");
    BootFile boot;
    boot.sha256 = sha256_hex(file);
    if (const KnownBuild* build = known_build(boot.sha256); build && build->startup_copy.end) {
        // Start-up copies this section before transferring control to it (KnownBuild::startup_copy).
        const StartupCopy& copy = build->startup_copy;
        if (copy.destination < kRamBase || copy.destination >= copy.end || copy.end > kBootFileAddress ||
            copy.source < kBootFileAddress || copy.source - kBootFileAddress > file.size() ||
            copy.end - copy.destination > file.size() - (copy.source - kBootFileAddress))
            return fail("KnownBuild::startup_copy isn't a section of the boot file copied below it");
        boot.base_ = copy.destination;
        boot.relocated_end_ = copy.end;
        boot.image_.resize(kBootFileAddress - copy.destination);
        std::ranges::copy(file.subspan(copy.source - kBootFileAddress, copy.end - copy.destination), boot.image_.begin());
    }
    boot.image_.insert(boot.image_.end(), file.begin(), file.end());
    return boot;
}

uint8_t BootFile::u8(uint32_t a) const {
    if (!mapped(a)) throw BootFileError("read outside the boot file at " + hex32(a));
    return image_[a - base()];
}

uint16_t BootFile::u16(uint32_t a) const {
    if (!mapped(a, 2)) throw BootFileError("read outside the boot file at " + hex32(a));
    return read_le16(image_.data() + (a - base()));
}

uint32_t BootFile::u32(uint32_t a) const {
    if (!mapped(a, 4)) throw BootFileError("read outside the boot file at " + hex32(a));
    return read_le32(image_.data() + (a - base()));
}

}  // namespace qilin
