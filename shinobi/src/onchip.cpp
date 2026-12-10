// Runtime code: no std::format.
#include "onchip.hpp"

#include <algorithm>
#include <array>

#include "bus.hpp"
#include "guest.hpp"
#include "system.hpp"

namespace shinobi {

namespace rt = qilin::rt;

namespace {

// What a register is to the port.
enum class Kind {
    Stored,  // kept and read back; the hardware's effect doesn't apply to a host (cache control, say)
    Fixed,   // reads give `reset`; writes stop (nothing the port provides could follow them)
};

struct Register {
    uint32_t address;
    unsigned size;  // bytes: the access size the hardware takes
    Kind kind;
    const char* name;
    uint32_t reset;  // its value at power-on
    uint32_t value;
    uint32_t forbid = 0;  // bits whose setting the port can't follow: a write with any of them stops
};

// SH7750 hardware manual, by address. Only what the game touches.
std::array g_registers{
    Register{0xFF000000u, 4, Kind::Stored, "PTEH", 0, 0},
    Register{0xFF000004u, 4, Kind::Stored, "PTEL", 0, 0},
    Register{0xFF000008u, 4, Kind::Stored, "TTB", 0, 0},
    Register{0xFF00000Cu, 4, Kind::Stored, "TEA", 0, 0},
    // MMUCR: address translation stays off (AT, bit 0): the port has no MMU. Initialisation can
    // write TLB entries with it off (the TLB arrays below). CCR: the caches' enables, write-back
    // and invalidate bits; there are no caches here.
    Register{0xFF000010u, 4, Kind::Stored, "MMUCR (MMU control)", 0, 0, 1u},
    Register{0xFF00001Cu, 4, Kind::Stored, "CCR (cache control)", 0, 0},
    Register{0xFF000020u, 4, Kind::Stored, "TRA", 0, 0},
    Register{0xFF000024u, 4, Kind::Stored, "EXPEVT", 0, 0},
    Register{0xFF000028u, 4, Kind::Stored, "INTEVT", 0, 0},
    Register{0xFF000034u, 4, Kind::Stored, "PTEA", 0, 0},
    // PDTRA: port A's data. On the Dreamcast bits 9-8 read the video cable: 0 is VGA, which the
    // port shows (640x480, progressive, 60 Hz: docs/roadmap-and-design-targets.md).
    Register{0xFF800030u, 2, Kind::Fixed, "PDTRA (port A: the video cable, VGA)", 0x0000u, 0},
    // The interrupt controller: NMI and IRL control, and the priorities of the on-chip sources
    // (timers, RTC, SCI, DMAC...). Kept for the runtime's interrupt delivery to read.
    Register{0xFFD00000u, 2, Kind::Stored, "ICR (interrupt control)", 0, 0},
    Register{0xFFD00004u, 2, Kind::Stored, "IPRA (TMU0-2, RTC priorities)", 0, 0},
    Register{0xFFD00008u, 2, Kind::Stored, "IPRB (WDT, REF, SCI priorities)", 0, 0},
    Register{0xFFD0000Cu, 2, Kind::Stored, "IPRC (GPIO, DMAC, SCIF, UDI priorities)", 0, 0},
    // The Katana initialiser configures the serial port pins before the bus.
    Register{0xFFE80020u, 2, Kind::Stored, "SCSPTR2 (serial port pins)", 0, 0},
};

// SH7750 hardware manual, sections 3.5.3 and 3.7. The address and data
// arrays share the valid bit. UTLB entries also share the dirty bit.
struct TlbEntry { uint32_t pteh, ptel, ptea; };
std::array<TlbEntry, 4> g_itlb{};
std::array<TlbEntry, 64> g_utlb{};
constexpr uint32_t kMmucr = 0xFF000010u;
constexpr uint32_t kPtehMask = 0xFFFFFCFFu, kPtelMask = 0x1FFFFDFFu;
constexpr uint32_t kValid = 1u << 8, kDirty = 1u << 2;
constexpr uint32_t kItlbDataMask = kPtelMask & ~(0x20u | kDirty | 1u);

Register* find(uint32_t a) {
    const auto it = std::lower_bound(g_registers.begin(), g_registers.end(), a,
                                     [](const Register& r, uint32_t x) { return r.address < x; });
    return it != g_registers.end() && it->address == a ? &*it : nullptr;
}

[[noreturn]] void unknown(uint32_t a, bool write, uint32_t v, unsigned n) {
    rt::log("%s: the game %s an on-chip register the port doesn't know: %08X (%u bytes, value %08X)", rt::app_name(),
            write ? "writes" : "reads", a, n, v);
    throw rt::Stop{rt::Stop::Unsupported, 0, a};  // the bus names the instruction
}

uint32_t read(uint32_t a, unsigned n) {
    Register* r = find(a);
    if (!r || r->size != n) unknown(a, false, 0, n);
    return r->value;
}

// A write to a register the port knows but can't follow: said as that, not as an unknown one.
[[noreturn]] void unfollowable(const Register& r, uint32_t v, unsigned n) {
    if (r.kind == Kind::Fixed)
        rt::log("%s: the game writes %s at %08X (%u bytes, value %08X), which the port keeps fixed", rt::app_name(), r.name, r.address, n, v);
    else
        rt::log("%s: the game writes %s at %08X (%u bytes, value %08X), setting bits %08X the port can't follow", rt::app_name(), r.name,
                r.address, n, v, v & r.forbid);
    throw rt::Stop{rt::Stop::Unsupported, 0, r.address};  // the bus names the instruction
}

void write(uint32_t a, uint32_t v, unsigned n) {
    Register* r = find(a);
    if (!r || r->size != n) unknown(a, true, v, n);
    if (r->kind == Kind::Fixed || (v & r->forbid)) unfollowable(*r, v, n);
    if (a == kMmucr && (v & 4u)) {
        for (auto& entry : g_itlb) entry.ptel &= ~kValid;
        for (auto& entry : g_utlb) entry.ptel &= ~kValid;
        v &= ~4u;
    }
    // A new timer priority can unmask a timer's interrupt already due (dreamcast/src/sh4.cpp
    // reads IPRA): the next poll looks.
    const bool timer_priority_changed = a == 0xFFD00004u && r->value != v;
    r->value = v;
    if (timer_priority_changed) rt::request_irq_poll();
}

void load_tlb() {
    const uint32_t index = (onchip_value(kMmucr) >> 10) & 63u;
    g_utlb[index] = {onchip_value(0xFF000000u) & kPtehMask,
                    onchip_value(0xFF000004u) & kPtelMask,
                    onchip_value(0xFF000034u) & 15u};
}

bool unified_tlb(uint32_t a) { return a >= 0xF6000000u; }
bool address_array(uint32_t a) { return (a & 0x01000000u) == 0; }
TlbEntry& tlb_entry(uint32_t a) {
    return unified_tlb(a) ? g_utlb[(a >> 8) & 63u] : g_itlb[(a >> 8) & 3u];
}

uint32_t tlb_read(uint32_t a, unsigned n) {
    if (n != 4 || (a & 3u)) unknown(a, false, 0, n);
    const TlbEntry& entry = tlb_entry(a);
    if (address_array(a)) {
        const uint32_t dirty = unified_tlb(a) ? (entry.ptel & kDirty) << 7 : 0;
        return entry.pteh | (entry.ptel & kValid) | dirty;
    }
    return (a & 0x00800000u) ? entry.ptea : entry.ptel;
}

void tlb_write(uint32_t a, uint32_t v, unsigned n) {
    if (n != 4 || (a & 3u) || (unified_tlb(a) && address_array(a) && (a & 0x80u))) unknown(a, true, v, n);
    TlbEntry& entry = tlb_entry(a);
    if (address_array(a)) {
        entry.pteh = v & kPtehMask;
        entry.ptel = (entry.ptel & ~kValid) | (v & kValid);
        if (unified_tlb(a)) entry.ptel = (entry.ptel & ~kDirty) | ((v >> 7) & kDirty);
    } else if (a & 0x00800000u) {
        entry.ptea = v & 15u;
    } else {
        entry.ptel = v & (unified_tlb(a) ? kPtelMask : kItlbDataMask);
    }
}

// Area 7's reserved part, 0x1C000000-0x1EFFFFFF (the SH7750's manual lists nothing there; the
// on-chip registers' area-7 copies start at 0x1F000000). The game's own code writes there
// (0x8C14655E, a library's set-up storing through an address built from r15: 0xBC60E73C), which
// the console ignores. Reads give 0, writes are dropped; the first few are logged.
unsigned g_reserved_logged = 0;
void note_reserved(uint32_t a, bool write, uint32_t v) {
    if (g_reserved_logged >= 8) return;
    ++g_reserved_logged;
#ifdef QILIN_BRINGUP
    rt::log("%s: %s area 7's reserved address %08X (value %08X), from %08X: ignored, as by the console", rt::app_name(),
            write ? "a write to" : "a read of", a, v, rt::g_pc);
#else
    rt::log("%s: %s area 7's reserved address %08X (value %08X): ignored, as by the console", rt::app_name(),
            write ? "a write to" : "a read of", a, v);
#endif
}
uint32_t reserved_read(uint32_t a, unsigned) { return note_reserved(a, false, 0), 0; }
void reserved_write(uint32_t a, uint32_t v, unsigned) { note_reserved(a, true, v); }
void reserved_block(uint32_t a, const uint8_t*, unsigned) { note_reserved(a, true, 0); }

// The caches' address and data arrays (0xF0000000-0xF7FFFFFF: instruction cache 0xF0/0xF1,
// operand cache 0xF5 here, its address array 0xF4 in dreamcast/src/sh4.cpp; the TLB arrays
// 0xF2/0xF3/0xF6/0xF7 are above). The port has no caches: memory is always what the CPU last wrote, so the libraries' flushes and invalidations
// (writes to an address array, 0x8C122C5C) have nothing to do, and a read finds no line valid.
uint32_t cache_read(uint32_t, unsigned) { return 0; }
void cache_write(uint32_t, uint32_t, unsigned) {}

}  // namespace

void map_onchip() {
    g_itlb.fill({});
    g_utlb.fill({});
    rt::g_load_tlb = load_tlb;
    rt::map({0xF0000000u, 0xF2000000u, "SH-4 instruction cache arrays (no cache)", cache_read, cache_write});
    rt::map({0xF2000000u, 0xF4000000u, "SH-4 instruction TLB arrays", tlb_read, tlb_write});
    rt::map({0xF5000000u, 0xF6000000u, "SH-4 operand cache data array (no cache)", cache_read, cache_write});
    rt::map({0xF6000000u, 0xF8000000u, "SH-4 unified TLB arrays", tlb_read, tlb_write});
    rt::map({0x1C000000u, 0x1F000000u, "area 7, reserved", reserved_read, reserved_write, reserved_block});
    std::sort(g_registers.begin(), g_registers.end(), [](const Register& x, const Register& y) { return x.address < y.address; });
    for (Register& r : g_registers) r.value = r.reset;
    // The store queues' QACR0/QACR1 (0xFF000038, 0xFF00003C) are the bus's own.
    rt::map({0xFF000000u, 0xFF000038u, "SH-4 cache and MMU registers", read, write});
    rt::map({0xFF000040u, 0xFF200000u, "SH-4 cache and MMU registers", read, write});
    rt::map({0xFF200000u, 0xFF400000u, "SH-4 break controller", read, write});
    rt::map({0xFF800000u, 0xFFA00000u, "SH-4 bus state controller", read, write});
    rt::map({0xFFC00000u, 0xFFC80000u, "SH-4 clock and standby control", read, write});
    rt::map({0xFFD00000u, 0xFFD80000u, "SH-4 interrupt controller", read, write});
    rt::map({0xFFE80020u, 0xFFE80022u, "SH-4 serial port pins", read, write});
}

uint32_t onchip_value(uint32_t address) {
    const Register* r = find(address);
    return r ? r->value : 0;
}

}  // namespace shinobi
