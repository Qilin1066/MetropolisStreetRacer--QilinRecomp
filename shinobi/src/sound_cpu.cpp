// Runtime code: no std::format.
//
// The sound CPU's side of the chip, from the AICA's published register map:
//   0x2890, 0x2894, 0x2898  timers A, B, C: bits 7-0 the count, bits 10-8 the
//                           prescale (a tick every 2^n samples, 44.1 kHz);
//                           counting up, a wrap from 0xFF sets the pending bit
//                           6, 7 or 8.
//   0x289C  SCIEB  the sound CPU's interrupt enables (bits 0-10)
//   0x28A0  SCIPD  its pending interrupts (the SH-4 writes bit 5 to raise one)
//   0x28A4  SCIRE  write ones to clear pending bits
//   0x28A8, 0x28AC, 0x28B0  SCILV0-2: bit i of SCILVk is bit k of source i's
//                           level (sources 7 and up share bit 7's)
//   0x28B4  MCIEB, 0x28B8 MCIPD, 0x28BC MCIRE: the same for the SH-4's
//                           interrupt; the sound CPU writes MCIPD bit 5 to raise it
//   0x2D00  INTREQ  (the sound CPU reads) the level of the interrupt taken
//   0x2D04  INTCLEAR (it writes 1) the end of it: the next can come
// The driver's FIQ handler (0x244 in Metropolis Street Racer's MANATEE.DRV) reads INTREQ, switches on
// the level (2: timer A, 5: the SH-4's interrupt), acknowledges in SCIRE and
// ends with INTCLEAR.
#include "sound_cpu.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <cstdio>
#include <mutex>
#include <optional>
#include <thread>

#include "aica.hpp"
#include "arm_guest.hpp"
#include "clock.hpp"
#include "pvr.hpp"
#include "sha256.hpp"
#include "sound.hpp"
#include "system.hpp"

namespace qilin::arm_rt {
extern const char g_driver_sha256[];  // the lifted driver's (qilin armlift's arm_table.cpp)
}

namespace qilin::armgen {
void arm_000000(qilin::arm_rt::Context& c);  // the reset vector (qilin armlift's)
void arm_00001c(qilin::arm_rt::Context& c);  // the FIQ vector
}  // namespace qilin::armgen

namespace shinobi::sound_cpu {

namespace arm = qilin::arm_rt;
namespace rt = qilin::rt;

namespace {

constexpr uint64_t kRate = 44100;
constexpr uint32_t kTimer = 0x2890u, kSciEb = 0x289Cu, kSciPd = 0x28A0u, kSciRe = 0x28A4u, kSciLv = 0x28A8u;
constexpr uint32_t kMciEb = 0x28B4u, kMciPd = 0x28B8u, kMciRe = 0x28BCu, kIntReq = 0x2D00u, kIntClear = 0x2D04u;
constexpr uint32_t kReset = 0x2C00u, kResetBit = 1u;
constexpr uint32_t kFromSh4 = 1u << 5;
constexpr uint32_t kFiqReturn = 0xFFFFFFF0u;  // where the FIQ handler "returns" to: no code is there

std::mutex g_lock;  // the registers below, shared by the SH-4's thread and the sound CPU's
std::condition_variable g_wake;
struct Timer {
    uint32_t count = 0, prescale = 0;
    uint64_t at = 0;  // the sample the count was taken at
} g_timer[3];
uint32_t g_scieb = 0, g_scipd = 0, g_scilv[3] = {}, g_mcieb = 0, g_mcipd = 0;
uint32_t g_level = 0;        // INTREQ: the level of the interrupt being taken
bool g_in_service = false;   // between taking an interrupt and INTCLEAR
// An ARM access and a reset write must not overlap. Reset goes through the
// register hook before AICA takes its mixer lock. A register access holds
// this for the whole bus access; a sound RAM access holds the mixer's lock
// (sound::lock, below), which a reset write takes too, so it needn't take this
// as well. An ARM access to its own reset register reaches the reset with this
// already held (t_bus_held).
std::mutex g_arm_bus;
thread_local bool t_bus_held = false;
struct BusHold {
    std::unique_lock<std::mutex> held{g_arm_bus, std::defer_lock};
    BusHold() {
        if (!t_bus_held) held.lock(), t_bus_held = true;
    }
    ~BusHold() {
        if (held.owns_lock()) t_bus_held = false;
    }
    BusHold(const BusHold&) = delete;
    BusHold& operator=(const BusHold&) = delete;
};
uint32_t g_reset = kResetBit;  // protected by g_lock
bool g_worker_started = false;
std::optional<std::size_t> g_driver_size;  // the lifted driver's length, for its SHA-256 at each start
std::atomic<uint64_t> g_generation{0};
thread_local uint64_t g_active_generation = 0;  // set only on the ARM worker
struct Reset {};

bool reset_pending() {
    return g_active_generation && g_active_generation != g_generation.load(std::memory_order_acquire);
}

void check_reset() {
    if (reset_pending()) throw Reset{};
}

// The ARM's hold on sound::lock for its sound RAM accesses (the ARM's thread's only). Taken at an
// access and kept until a register access (whose device functions take the lock themselves), a
// sleep, or an access or poll that finds another thread (the SH-4's, the mixer's) waiting for
// it, which then gets it before the ARM takes it again: some fifteen accesses a lock instead of
// one. A reset takes the lock too, so none happens while it is held; it is checked for each time
// it's taken. Never destroyed: the process can end with the ARM's thread holding it.
std::unique_lock<std::mutex>& g_ram_hold = *new std::unique_lock<std::mutex>;
void release_ram();
void hold_ram() {
    if (g_ram_hold.owns_lock()) {
        if (!dreamcast::sound::lock_wanted()) return;
        release_ram();
    }
    g_ram_hold = dreamcast::sound::lock();
    check_reset();
}
void release_ram() {
    if (!g_ram_hold.owns_lock()) return;
    g_ram_hold.unlock();
    // A waiter takes it within a few microseconds; one the system has put aside isn't waited
    // for longer, so as not to hold up the ARM's timer interrupts.
    if (!dreamcast::sound::lock_wanted()) return;
    const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(50);
    while (dreamcast::sound::lock_wanted() && std::chrono::steady_clock::now() < until) {
    }
}

uint64_t samples_now() { return dreamcast::samples_at(dreamcast::guest_ns(), kRate); }

void notify_main_cpu() {
    if (g_mcipd & g_mcieb) dreamcast::raise_external_event(1);
    else dreamcast::clear_external_event(1);
}

// The timers brought up to `now`: each wrap sets its pending bit.
void tick(uint64_t now) {
    for (unsigned k = 0; k < 3; ++k) {
        Timer& t = g_timer[k];
        const uint64_t ticks = (now >> t.prescale) - (t.at >> t.prescale);
        t.at = now;
        if (!ticks) continue;
        const uint64_t total = t.count + ticks;
        if (total > 0xFFu) {
            const uint32_t bit = 1u << (6 + k);
            g_scipd |= bit;
            const bool newly_pending = !(g_mcipd & bit);
            g_mcipd |= bit;
            if (newly_pending && (g_mcieb & bit)) notify_main_cpu();
        }
        t.count = static_cast<uint32_t>(total & 0xFFu);
    }
}

// The samples until a timer next wraps.
uint64_t samples_to_next_wrap(uint64_t now) {
    uint64_t best = UINT64_MAX;
    for (const Timer& t : g_timer) {
        const uint64_t per = uint64_t{1} << t.prescale;
        const uint64_t into = now & (per - 1);
        best = std::min(best, (0x100u - t.count) * per - into);
    }
    return best;
}

unsigned level_of(unsigned source) {
    const unsigned bit = source < 7 ? source : 7;
    return ((g_scilv[0] >> bit) & 1u) | ((g_scilv[1] >> bit) & 1u) << 1 | ((g_scilv[2] >> bit) & 1u) << 2;
}

// An interrupt due to the sound CPU: the lowest-numbered pending enabled source.
bool due(unsigned& level) {
    const uint32_t p = g_scipd & g_scieb & 0x7FFu;
    if (!p || g_in_service) return false;
    level = level_of(static_cast<unsigned>(std::countr_zero(p)));
    return true;
}

// The core takes FIQ: SPSR_fiq = CPSR, FIQ mode with IRQ and FIQ masked, lr the return; the
// vector runs and returns with an exception return (CPSR from SPSR).
void take_fiq(arm::Context& c) {
    const uint32_t cpsr = arm::cpsr(c);
    arm::set_mode(c, arm::kFiq, 0x1Cu);
    c.spsr_fiq = cpsr;
    c.control |= arm::kFiqDisable | arm::kIrqDisable;
    c.r[14] = kFiqReturn + 4;  // the handler subtracts 4
    qilin::armgen::arm_00001c(c);
    if (c.ret != kFiqReturn) arm::stop(arm::Stop::BadReturn, 0x1Cu, c.ret);
}

unsigned g_idle = 0;  // polls in a row that found nothing to do

// QILIN_SOUND_STATS: the driver's polls, accesses and interrupts every 10 s of guest time (the
// ARM's thread only: its own counts, no locks).
struct Stats {
    uint64_t polls = 0, ram = 0, registers = 0, fiqs = 0, sleeps = 0;
    uint64_t from = 0;  // the guest time counted from
};
Stats g_stats;
const bool g_stats_on = [] {
    const char* e = std::getenv("QILIN_SOUND_STATS");
    return e && *e && *e != '0';
}();
void report_stats() {
    const uint64_t now = dreamcast::guest_ns();
    if (!g_stats.from) g_stats.from = now;
    if (now - g_stats.from < 10'000'000'000u) return;
    const double s = double(now - g_stats.from) / 1e9;
    rt::log("sound CPU: %.0f polls, %.0f sound RAM and %.0f register accesses, %.0f FIQs and %.0f sleeps a second",
            double(g_stats.polls) / s, double(g_stats.ram) / s, double(g_stats.registers) / s, double(g_stats.fiqs) / s,
            double(g_stats.sleeps) / s);
    g_stats = Stats{};
    g_stats.from = now;
}

void poll(arm::Context& c) {
    if (dreamcast::sound::lock_wanted()) release_ram();
    if (g_stats_on) ++g_stats.polls, report_stats();
    check_reset();
    if (c.control & arm::kFiqDisable) return;
    unsigned level = 0;
    {
        std::unique_lock held(g_lock);
        check_reset();
        const uint64_t now = samples_now();
        tick(now);
        if (due(level)) {
            g_level = level, g_in_service = true;
        } else {
            level = 8;
            if (++g_idle >= 256) {
                g_idle = 0;
                const uint64_t ns = std::min<uint64_t>(samples_to_next_wrap(now) * 1'000'000'000u / kRate, 1'000'000u);
                if (g_ram_hold.owns_lock()) g_ram_hold.unlock();
                // A write can raise an interrupt or bring a timer deadline forward.
                g_wake.wait_for(held, std::chrono::nanoseconds(ns));
                if (g_stats_on) ++g_stats.sleeps;
            }
        }
    }
    if (level != 8) {
        g_idle = 0;
        if (g_stats_on) ++g_stats.fiqs;
        take_fiq(c);
        return;
    }
}

void run();

void access_reset(bool write, uint32_t& v, unsigned shift, uint32_t mask) {
    const BusHold bus;
    const auto ram = dreamcast::sound::lock();  // no sound RAM access of the ARM's straddles it
    const std::lock_guard held(g_lock);
    if (!write) {
        v = (g_reset & mask) >> shift;
        return;
    }
    const uint32_t previous = g_reset;
    g_reset = (g_reset & ~mask) | ((v << shift) & mask);
    if (!((previous ^ g_reset) & kResetBit)) return;
    // A driver the boot program carries (18 Wheeler's) is uploaded to address zero before the
    // reset is released: only the driver that was lifted may run. Checked here, at the release,
    // on the SH-4's thread: the guest is sound RAM's only writer and can't change it during this
    // store (the mixer's lock is held), and the sound CPU is still held. (Checked later on the
    // sound CPU's thread, the guest's next stores could race the hash.) A mismatch stops the
    // guest, with its backtrace.
    if (!(g_reset & kResetBit) && g_driver_size &&
        qilin::sha256_hex({dreamcast::sound_ram(), *g_driver_size}) != arm::g_driver_sha256) {
        g_reset = previous;
        rt::log("%s: the sound RAM at reset release does not hold the lifted driver", rt::app_name());
        throw rt::Stop{rt::Stop::Unsupported, 0, 0x00702C00u};
    }
    g_in_service = false;
    g_level = 0;
    g_generation.fetch_add(1, std::memory_order_release);
    if (!(g_reset & kResetBit) && !g_worker_started) {
        std::thread(run).detach();
        g_worker_started = true;
    }
    g_wake.notify_one();
}

// The registers both sides see; anything else is the chip's register file.
bool access(uint32_t off, bool write, uint32_t& v, unsigned size) {
    const uint32_t lane = off & 3u;
    off &= ~3u;
    const bool ours = (off >= kTimer && off <= kMciRe) || off == kIntReq || off == kIntClear || off == kReset;
    if (!ours) return false;
    if ((size != 4 && size != 2 && size != 1) || (lane & (size - 1))) throw rt::Stop{rt::Stop::Unsupported, 0, off + lane};
    const unsigned shift = lane * 8;
    const uint32_t mask = (size == 1 ? 0xFFu : size == 2 ? 0xFFFFu : 0xFFFFFFFFu) << shift;
    if (off == kReset) {
        access_reset(write, v, shift, mask);
        return true;
    }
    std::lock_guard held(g_lock);
    tick(samples_now());
    if (!write) {
        if (off >= kTimer && off < kSciEb) {
            const Timer& t = g_timer[(off - kTimer) / 4];
            v = t.prescale << 8 | t.count;
        } else if (off == kSciEb) v = g_scieb;
        else if (off == kSciPd) v = g_scipd;
        else if (off >= kSciLv && off < kMciEb) v = g_scilv[(off - kSciLv) / 4];
        else if (off == kMciEb) v = g_mcieb;
        else if (off == kMciPd) v = g_mcipd;
        else if (off == kIntReq) v = g_level;
        else v = 0;
        v = (v & mask) >> shift;
        return true;
    }
    v = (v << shift) & mask;
    const auto merge = [&](uint32_t previous, uint32_t valid) { return ((previous & ~mask) | v) & valid; };
    if (off >= kTimer && off < kSciEb) {
        Timer& t = g_timer[(off - kTimer) / 4];
        const uint32_t value = merge(t.prescale << 8 | t.count, 0x7FFu);
        t.count = value & 0xFFu;
        t.prescale = value >> 8;
    } else if (off == kSciEb) g_scieb = merge(g_scieb, 0x7FFu);
    else if (off == kSciPd) g_scipd |= v & kFromSh4;  // only the SH-4's interrupt can be raised by writing
    else if (off == kSciRe) g_scipd &= ~v;
    else if (off >= kSciLv && off < kMciEb) {
        uint32_t& level = g_scilv[(off - kSciLv) / 4];
        level = merge(level, 0xFFu);
    } else if (off == kMciEb) {
        g_mcieb = merge(g_mcieb, 0x7FFu);
        notify_main_cpu();
    } else if (off == kMciPd) {
        g_mcipd |= v & kFromSh4;
        notify_main_cpu();
    } else if (off == kMciRe) {
        g_mcipd &= ~v;
        notify_main_cpu();
    } else if (off == kIntClear) {
        if (v & 1u) g_in_service = false, g_level = 0;
    }
    g_wake.notify_one();
    return true;
}

// The chip's registers are 16 bits wide, one to each 32-bit word; the driver also reads and
// writes them a byte or a half at a time (0x2001, the high byte of a DSP register's word).
// Preserve access width so byte writes merge under the same lock as word writes.
uint32_t reg_read(uint32_t off, unsigned n) {
    if ((n != 1 && n != 2 && n != 4) || (off & (n - 1u))) arm::stop(arm::Stop::Unsupported, arm::g_pc, off);
    if (g_stats_on) ++g_stats.registers;
    release_ram();
    const BusHold held;
    check_reset();
    return rt::bus_read(0x00700000u + off, n);
}
void reg_write(uint32_t off, uint32_t v, unsigned n) {
    if ((n != 1 && n != 2 && n != 4) || (off & (n - 1u))) arm::stop(arm::Stop::Unsupported, arm::g_pc, off);
    if (g_stats_on) ++g_stats.registers;
    release_ram();
    const BusHold held;
    check_reset();
    rt::bus_write(0x00700000u + off, v, n);
    g_idle = 0;
}

void execute() {
    struct Release {
        ~Release() { release_ram(); }
    } const release;
    arm::Context c;
    g_idle = 0;
    arm::g_pc = 0;
    try {
        qilin::armgen::arm_000000(c);
        if (!reset_pending()) rt::fatal("the sound driver's start-up returned unexpectedly (%08X)", c.ret);
    } catch (const Reset&) {
        return;
    } catch (const arm::Stop& s) {
        if (reset_pending()) return;
        static constexpr const char* kKind[] = {"an access nothing handles", "an instruction this core doesn't run",
                                                "a jump to no function", "a return to an unexpected address",
                                                "an operation the port doesn't support"};
        static_assert(std::size(kKind) == arm::Stop::Unsupported + 1, "a name for each of arm::Stop's kinds");
        for (std::FILE* out : {stderr, rt::log_file()})
            if (out) rt::write_build_line(out);
        rt::log("%s: the sound driver stopped: %s at %06X (value %08X)", rt::app_name(), s.kind < std::size(kKind) ? kKind[s.kind] : "a stop of an unknown kind",
                s.pc, s.value);
        for (std::FILE* out : {stderr, rt::log_file()}) {
            if (!out) continue;
            for (int i = 0; i < 16; ++i) std::fprintf(out, "  r%-2d %08X%s", i, c.r[i], i % 4 == 3 ? "\n" : "");
        }
        rt::end(3);
    } catch (const rt::Stop& s) {
        if (reset_pending()) return;
        rt::log("%s: the sound driver hit a bus error at ARM PC %06X", rt::app_name(), arm::g_pc);
        // The report in the sound CPU's terms: rt::report gave the SH-4's instruction (0 in a
        // release build, or the game thread's, read across threads) as where it stopped.
        for (std::FILE* out : {stderr, rt::log_file()}) {
            if (!out) continue;
            rt::write_build_line(out);
            std::fprintf(out, "stopped: a bus access by the sound driver\n  at ARM %06X, address or value %08X\n", arm::g_pc, s.value);
            for (int i = 0; i < 16; ++i) std::fprintf(out, "  r%-2d %08X%s", i, c.r[i], i % 4 == 3 ? "\n" : "");
            rt::write_report_note(out);
        }
        rt::end(3);
    }
}

void run() {
    for (;;) {
        {
            std::unique_lock held(g_lock);
            g_wake.wait(held, [] {
                return !(g_reset & kResetBit) && g_active_generation != g_generation.load(std::memory_order_relaxed);
            });
            g_active_generation = g_generation.load(std::memory_order_relaxed);
        }
        execute();
    }
}

}  // namespace

Session::Session(std::optional<std::size_t> driver_size) {
    // The release's hash reads this much of sound RAM (2 MB): more would read past it.
    constexpr std::size_t kSoundRamBytes = 2u << 20;
    if (driver_size && *driver_size > kSoundRamBytes)
        rt::fatal("a sound driver of %zu bytes, which sound RAM (%zu bytes) can't hold", *driver_size, kSoundRamBytes);
    g_driver_size = driver_size;
    // Sound RAM straight from the chip's array, under the lock its device functions take
    // (aica.cpp's ram_read and ram_write: with this driver, the lock and a copy), held from
    // access to access (hold_ram). Not through the bus: its lookup, and a lock for each access,
    // cost the ARM's thread more than its own work. QILIN_TRACE_BUS, which lists the bus's
    // accesses, keeps the bus.
    if (!std::getenv("QILIN_TRACE_BUS")) {
        arm::g_ram_read = [](uint32_t off, unsigned size) {
            if (g_stats_on) ++g_stats.ram;
            hold_ram();
            uint32_t v = 0;
            std::memcpy(&v, dreamcast::sound_ram() + off, size);
            return v;
        };
        arm::g_ram_write = [](uint32_t off, uint32_t value, unsigned size) {
            if (g_stats_on) ++g_stats.ram;
            hold_ram();
            std::memcpy(dreamcast::sound_ram() + off, &value, size);
            g_idle = 0;
        };
    } else {
        arm::g_ram_read = [](uint32_t off, unsigned size) {
            const BusHold held;
            check_reset();
            return rt::bus_read(0x00800000u + off, size);
        };
        arm::g_ram_write = [](uint32_t off, uint32_t value, unsigned size) {
            const BusHold held;
            check_reset();
            rt::bus_write(0x00800000u + off, value, size);
            g_idle = 0;
        };
    }
    arm::g_reg_read = reg_read;
    arm::g_reg_write = reg_write;
    arm::g_poll = poll;
    dreamcast::set_sound_cpu({access});
}

Session::~Session() {
    // The worker is process-lifetime (it waits for the next reset release);
    // unhooking stops the chip from reaching it.
    dreamcast::set_sound_cpu({});
}

}  // namespace shinobi::sound_cpu
