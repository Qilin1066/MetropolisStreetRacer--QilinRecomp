// The two things a Dreamcast disc boots from: IP.BIN and the boot file.
//
// IP.BIN is the disc's system area: the first 16 sectors (32 KiB) of the
// high-density area. The console's boot ROM loads it at 0x8C008000. Its
// first 256 bytes are text fields describing the disc ("meta information"),
// one of which names the boot file. The rest is Sega's bootstrap code.
//
// The boot file (1ST_READ.BIN on almost every disc) is the game's program: a
// flat image with no header and no section table, loaded at 0x8C010000 and
// entered at its first byte. Code, literal pools and data are mixed; nothing
// in the file says which is which. On a GD-ROM it is stored as it is loaded
// (only discs made to boot from CD-R scramble it).
//
// Runtime code: no std::format (see CMakeLists.txt).
#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <filesystem>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace qilin {

// The Dreamcast's 16 MiB of RAM, as programs address it (the cached P1 view).
inline constexpr uint32_t kRamBase = 0x8C000000u;
inline constexpr uint32_t kRamSize = 16u << 20;
inline constexpr uint32_t kIpBinAddress = 0x8C008000u;
inline constexpr uint32_t kIpBinSize = 0x8000u;
inline constexpr uint32_t kBootFileAddress = 0x8C010000u;

// IP.BIN's meta information. Fields are fixed-width ASCII, padded with
// spaces; trailing spaces are removed here.
struct IpBin {
    std::string hardware_id;     // "SEGA SEGAKATANA"
    std::string maker_id;        // "SEGA ENTERPRISES"
    std::string device_info;     // checksum, medium and disc number: "1234 GD-ROM1/1"
    std::string area_symbols;    // regions the disc runs in: 'J', 'U', 'E'
    std::string peripherals;     // hexadecimal bit field, as written
    std::string product_number;  // "MK-51012"
    std::string version;         // "V1.000"
    std::string release_date;    // "YYYYMMDD"
    std::string boot_file;       // "1ST_READ.BIN"
    std::string publisher;
    std::string title;

    // Bit 0 of the peripherals field: the game runs on Windows CE. That is a
    // different system layer from Sega's Katana libraries, so it matters here.
    bool uses_windows_ce = false;
    // Bit 4: the game supports a VGA box.
    bool supports_vga = false;

    // `data` is IP.BIN, or at least its first 256 bytes.
    static std::expected<IpBin, std::string> parse(std::span<const uint8_t> data);
};

struct FunctionRange {
    uint32_t entry;
    uint32_t end;
};

struct CodeTableRange {
    uint32_t address;
    uint32_t count;
    uint32_t stride = 4;  // bytes between callback pointers
};

// A braf whose offset is chosen outside its function, among whole functions: no switch to resolve.
struct BranchToFunctions {
    uint32_t at;
    std::array<uint32_t, 3> targets;
};

struct JumpReturn {
    uint32_t jump;
    uint32_t resume;
};

// A section start-up copies below the load address and runs there. The analysis image holds it at
// both addresses, so PC-relative references from either copy lift correctly.
struct StartupCopy {
    uint32_t source = 0;       // where it is in the file, as loaded at kBootFileAddress
    uint32_t destination = 0;  // where start-up copies it, below kBootFileAddress
    uint32_t end = 0;          // one past its copy's last byte (0: no copy)
};

// A command dispatch table in an ARM sound driver (arm/lifter.hpp's DispatchTable): its entries
// become functions where the driver's own code gives no edge to them.
struct ArmDispatchTable {
    uint32_t base;
    uint32_t count;
    bool relative_words;  // unsigned 16-bit displacements from base, or absolute 32-bit addresses
};

// Programs this port supports, recognised by SHA-256: the game's table, in
// <game>/recomp/known_builds.cpp, says what each is and what it needs.
struct KnownBuild {
    std::string_view sha256;
    std::string_view file;            // its name on the disc
    std::string_view product_number;
    std::string_view version;
    std::string_view title;           // the disc's title and what this program is
    uint32_t setjmp = 0;              // its C library's setjmp, if known (0: none)
    // Functions the port replaces with native code instead of lifting them: qilin lift emits each
    // as a call to the native registered at its address (rt::replaced), and stops if there is none.
    std::span<const uint32_t> replaced = {};
    // Wait loops: heads of loops that only an interrupt can end (they poll a flag a handler
    // changes). qilin lift makes the host wait there for the next interrupt (QILIN_IDLE, guest.hpp)
    // instead of going round as fast as it can.
    std::span<const uint32_t> idle = {};
    // Per-picture steps: single-precision ftrc instructions turning the game's frame rate into a
    // whole number it adds to a clock once a picture. qilin lift makes each a call to
    // rt::frame_step (guest.hpp), which keeps the game's sums when the port draws more pictures
    // than the game asked for (docs/runtime.md, "Frame rate").
    std::span<const uint32_t> frame_steps = {};
    // Functions the port wraps: qilin lift keeps each lifted, as <name>_body, and makes the
    // function a call to the port's wrapper with it (rt::wrapped), which decides when it runs.
    std::span<const uint32_t> wrapped = {};
    // Entrypoints reached through firmware transfers and indirect callbacks where the CFG has no edge.
    std::span<const uint32_t> extra_entries = {};
    bool variable_fp_bank = false;  // calls may enter with either register bank selected
    uint32_t interrupt_entry = 0;   // receives the interrupted code's FPSCR
    std::span<const uint32_t> dynamic_fp_entries = {};  // shared helpers using their caller's FPSCR
    std::span<const FunctionRange> function_ranges = {};
    std::span<const CodeTableRange> callback_tables = {};
    std::span<const CodeTableRange> branch_tables = {};
    std::span<const BranchToFunctions> branches_to_functions = {};
    std::span<const JumpReturn> jump_returns = {};
    uint32_t sound_driver_offset = 0;  // ARM program embedded in this boot file
    uint32_t sound_driver_size = 0;
    std::span<const ArmDispatchTable> sound_dispatch_tables = {};  // in that driver (qilin armlift)
    StartupCopy startup_copy = {};
    // The embedded driver's SHA-256 (its sound_driver_size bytes): how another build of the game
    // that carries the same driver is found to (find_sound_driver).
    std::string_view sound_driver_sha256 = {};
};
// The game's own table (<game>/recomp/known_builds.cpp), and lookups in it.
std::span<const KnownBuild> known_builds();
const KnownBuild* known_build(std::string_view sha256_hex);
// The SHA-256 of the known build that is `file` on disc `product`: a programming error if none.
std::string_view known_sha256(std::string_view file, std::string_view product);
// A known build's embedded sound driver (KnownBuild::sound_driver_sha256), byte for byte, in
// another program: an unchecked build of the game (qilin lift --unchecked), which carries its
// region's copy of the same driver somewhere else. Where it is, and the build it is the driver of
// (whose dispatch tables it has); nothing if no known driver is there. The driver's first two
// words are the ARM's exception vectors (branches, or loads into PC): only offsets that start
// so are hashed.
struct FoundDriver {
    uint32_t offset = 0, size = 0;
    const KnownBuild* build = nullptr;
};
std::optional<FoundDriver> find_sound_driver(std::span<const uint8_t> program);
// The C library's setjmp in a program loaded at `base`, by its shape: it keeps the stack pointer,
// the return address and the registers a call preserves (r8 to r14) through r4 and returns 0,
// with no branch on the way. 0 if not exactly one routine does. An unchecked build has no table to
// name it, and without it the library's threads stop at their first switch: a longjmp to a call of
// setjmp needs that call lifted resumable.
uint32_t find_setjmp(std::span<const uint8_t> program, uint32_t base);
// An unchecked build's natives (qilin lift --unchecked): the functions the game's own part finds
// in it by their shape, to replace as a known build's are (KnownBuild::replaced), given the
// program loaded at `base` and its functions' starts (sorted). The game's known_builds.cpp sets
// it when it has such parts; null (none) otherwise.
using FindUncheckedReplaced = std::vector<uint32_t> (*)(std::span<const uint8_t> program, uint32_t base,
                                                        std::span<const uint32_t> functions);
inline FindUncheckedReplaced g_find_unchecked_replaced = nullptr;
// The same for a game that finds more than natives in such a build: everything a KnownBuild would
// say of it (each list sorted). Where it is set, it is asked instead.
struct UncheckedBuild {
    std::vector<uint32_t> replaced, wrapped, idle, frame_steps, extra_entries;
    uint32_t setjmp = 0;
};
using FindUncheckedParts = UncheckedBuild (*)(std::span<const uint8_t> program, uint32_t base, std::span<const uint32_t> functions);
inline FindUncheckedParts g_find_unchecked_parts = nullptr;

// Thrown only for programming errors: reading outside the image.
struct BootFileError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

class BootFile {
public:
    // Errors (unreadable file, empty, larger than RAM) come back as a
    // message, never a crash.
    static std::expected<BootFile, std::string> load(const std::filesystem::path& path);
    static std::expected<BootFile, std::string> parse(std::span<const uint8_t> file);

    std::string sha256;  // of the whole file, lower-case hex

    uint32_t base() const { return base_; }
    uint32_t entry() const { return kBootFileAddress; }
    uint32_t relocated_end() const { return relocated_end_; }
    uint32_t end() const { return base() + static_cast<uint32_t>(image_.size()); }
    std::span<const uint8_t> image() const { return image_; }
    std::span<const uint8_t> file_image() const { return image().subspan(kBootFileAddress - base()); }
    bool mapped(uint32_t a, uint32_t n = 1) const {
        const uint64_t limit = uint64_t(a) + n;
        return a >= kBootFileAddress ? limit <= end() : a >= base() && limit <= relocated_end_;
    }

    // Little-endian reads at guest addresses.
    uint8_t u8(uint32_t a) const;
    uint16_t u16(uint32_t a) const;
    uint32_t u32(uint32_t a) const;

private:
    uint32_t base_ = kBootFileAddress;
    uint32_t relocated_end_ = kBootFileAddress;
    std::vector<uint8_t> image_;
};

inline uint16_t read_le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }
inline uint32_t read_le32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

}  // namespace qilin
