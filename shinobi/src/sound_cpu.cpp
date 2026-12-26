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
//
// SCIPD/MCIPD bit 10 is the one-sample interval: set at every sample. Bit 4, the end of the
// chip's own DMA (0x2880-0x288C, sound RAM to and from its registers), never comes: the port
// doesn't run that DMA, and says so the first time a driver starts it.
//
// The driver's thread sleeps while the driver only waits: when its polls stop changing anything
// (no sound RAM store that changes a value, other than into the frames of the calls its main loop
// makes; no register store that changes one or does something; no register read that differs from
// the last), until the next timer wrap or sample interrupt, or an SH-4 store to these registers,
// wakes it. A wait for an interrupt the sound CPU takes (an enabled source) wakes early by the
// host's lateness (a 90th percentile, at most 0.4 ms) and waits the rest out awake without
// running the driver, so the interrupt is taken at its sample, not up to the host timer's step
// late (sound_wait.hpp). A timer reload in the interrupt's handler counts from the wrap, as the chip's handler runs within a sample of it, so a late wake or a
// preempted thread doesn't stretch the driver's tick.
//
// The cycle budget: the driver runs no faster than the chip's ARM7 could. Each poll adds the
// cycles the lifted code has counted since the last (arm_guest.hpp: an instruction or a data
// access at sound RAM's 4-clock cycle, at 22.5792 MHz, 512 a sample) to the ARM's own clock; once
// that is a millisecond ahead of the chip's samples the thread sleeps until they catch up, or
// until the next interrupt (woken early as above), whichever is first. The interrupts are still
// taken at their samples (a poll takes a due one whatever the budget), so the timers and FIQ keep
// their timing; only a loop that goes round faster than the chip could (the drivers' rounds of
// the 64 channels) is slowed to the chip's pace. An ARM clock fallen behind (a late wake, a
// preempted thread) catches up by at most 20 ms. QILIN_SOUND_CPU_MHZ sets the clock (0: no budget).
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
#include <utility>

#include "aica.hpp"
#include "arm_guest.hpp"
#include "clock.hpp"
#include "pvr.hpp"
#include "sha256.hpp"
#include "sound.hpp"
#include "sound_wait.hpp"
#include "qilin/host/short_memory.hpp"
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
constexpr uint32_t kDmaHi = 0x288Cu, kDmaStart = 1u;  // the chip's DMA: DEXE, 0x288C bit 0
constexpr uint32_t kFromSh4 = 1u << 5, kSampleInterval = 1u << 10;
constexpr uint32_t kFiqReturn = 0xFFFFFFF0u;  // where the FIQ handler "returns" to: no code is there
constexpr uint64_t kNever = UINT64_MAX;
constexpr double kArmMhz = 22.5792;  // the AICA's 45.1584 MHz halved: the ARM7DI's clock

std::mutex g_lock;  // the registers below, shared by the SH-4's thread and the sound CPU's
std::condition_variable g_wake;  // the worker's wait for a reset release
struct Timer {
    uint32_t count = 0, prescale = 0;
    uint64_t at = 0;  // the sample the count was taken at
    // The sample of its first wrap since its count was last written, or kNever.
    uint64_t wrapped = kNever;
    bool owed = false;  // a wrap a late reload found: its interrupt outlasts the handler's acknowledgement
} g_timer[3];
uint32_t g_scieb = 0, g_scipd = 0, g_scilv[3] = {}, g_mcieb = 0, g_mcipd = 0;
uint64_t g_sample = 0;       // the last sample the sample-interval bit was set for
uint32_t g_level = 0;        // INTREQ: the level of the interrupt being taken
bool g_in_service = false;   // between taking an interrupt and INTCLEAR
uint64_t g_deliverable = 0;  // the sample of the last SCIEB store that enabled a source
uint64_t g_cleared_at = 0;   // the sample of the ARM's last INTCLEAR (its access time)
std::atomic<bool> g_dma_reported{false};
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

void raise(uint32_t bit) {
    g_scipd |= bit;
    const bool newly_pending = !(g_mcipd & bit);
    g_mcipd |= bit;
    if (newly_pending && (g_mcieb & bit)) notify_main_cpu();
}

// The timers brought up to `now`: each wrap sets its pending bit. Each sample sets bit 10.
void tick(uint64_t now) {
    for (unsigned k = 0; k < 3; ++k) {
        Timer& t = g_timer[k];
        if (now <= t.at) continue;
        const uint64_t from = t.at >> t.prescale, ticks = (now >> t.prescale) - from;
        t.at = now;
        if (!ticks) continue;
        const uint64_t total = t.count + ticks;
        if (total > 0xFFu) {
            if (t.wrapped == kNever) t.wrapped = (from + (0x100u - t.count)) << t.prescale;
            raise(1u << (6 + k));
        }
        t.count = static_cast<uint32_t>(total & 0xFFu);
    }
    if (now > g_sample) {
        g_sample = now;
        raise(kSampleInterval);
    }
}

// The samples from `now` to a timer's next wrap.
uint64_t samples_to_wrap(const Timer& t, uint64_t now) {
    const uint64_t per = uint64_t{1} << t.prescale;
    return (0x100u - t.count) * per - (now & (per - 1));
}

// The samples until the next interrupt the chip raises by itself: a timer's wrap, or the next
// sample's while the sound CPU takes that one. (A driver may poll a timer's pending bit without
// its interrupt enabled.)
uint64_t samples_to_next_event(uint64_t now) {
    if ((g_scieb & kSampleInterval) && !(g_scipd & kSampleInterval)) return 1;
    uint64_t best = UINT64_MAX;
    for (const Timer& t : g_timer) best = std::min(best, samples_to_wrap(t, now));
    return best;
}

// The samples until the next interrupt the sound CPU would take: an enabled source's timer wrap or
// sample, one not pending already, or kNever.
uint64_t samples_to_interrupt(uint64_t now) {
    uint64_t best = kNever;
    if ((g_scieb & kSampleInterval) && !(g_scipd & kSampleInterval)) best = 1;
    for (unsigned k = 0; k < 3; ++k) {
        const uint32_t bit = 1u << (6 + k);
        if ((g_scieb & bit) && !(g_scipd & bit)) best = std::min(best, samples_to_wrap(g_timer[k], now));
    }
    return best;
}

// A timer's count written. The sound CPU's reload of a timer that has wrapped, from the handler
// of the interrupt it is taking, counts from the wrap (or from when the interrupt could first be
// taken, if later: its enable): the chip's handler gets there within a sample, and the port's,
// behind a late wake or a preempted thread, would otherwise lose the time between and slow the
// driver's tick.
// A reload so late that it has wrapped again since raises the interrupt again, as the chip would
// have by now, and keeps it past the handler's acknowledgement of the one it is taking.
void write_count(Timer& t, uint32_t value, bool from_handler, uint64_t now) {
    const uint64_t wrapped = t.wrapped;
    t.wrapped = kNever;
    t.owed = false;
    t.count = value & 0xFFu;
    const uint32_t prescale = value >> 8;
    if (from_handler && wrapped != kNever && prescale == t.prescale) {
        const uint64_t from = std::max(wrapped, g_deliverable);
        if (from < now) {
            t.at = from;
            tick(now);
            t.owed = t.wrapped != kNever;
            return;
        }
    }
    t.prescale = prescale;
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

// Polls in a row that changed nothing: no sound RAM store that changed a value outside the
// stack's dead part, no register store that changed one or has an effect, no register read that
// differed from that register's last (the ARM's thread only).
unsigned g_idle = 0;
constexpr unsigned kIdlePolls = 256;
uint32_t g_last_read[0x10000];  // each register offset's last value read by the sound CPU
// The highest stack pointer at a poll since the last sleep (outside FIQ and IRQ: the main loop's
// head, once it has come round): the stack below it, down to the stack pointer of the store, is
// the frames of the calls the loop makes, dead each time it comes round however their contents
// change from one call to the next. (64 bytes under the stack pointer: a push's stores come
// before its new stack pointer.)
uint32_t g_frame_top = 0;
const arm::Context* g_context = nullptr;  // the running driver's
bool in_dead_frames(uint32_t off) {
    if (!g_context) return false;
    const uint32_t mode = g_context->control & 0x1Fu;
    if (mode == arm::kFiq || mode == arm::kIrq) return false;
    return off < g_frame_top && off + 64u >= (g_context->r[13] & arm::kRamMask);
}
void progress() { g_idle = 0; }

// A register store with an effect beyond the value it leaves: a channel's word 0 (KYONEX), the
// MIDI output buffer (0x280C's low byte; its high byte, MSLC, only selects the monitored
// channel), the DMA, timers and interrupts, the reset and the clock.
bool has_effect(uint32_t off, unsigned n) {
    return (off < 0x2000u && (off & 0x7Cu) == 0) || (off <= 0x280Cu && off + n > 0x280Cu) ||
           (off >= 0x2880u && off < 0x3000u);
}

namespace sw = shinobi::sound_wait;
// The host's lateness waking from a timed sleep (the ARM's thread only): a wait for an interrupt
// wakes this early and waits the rest out awake.
sw::Lateness g_lateness;

// QILIN_SOUND_STATS: the driver's polls, accesses and interrupts every 10 s of guest time (the
// ARM's thread only: its own counts, no locks).
struct Stats {
    uint64_t polls = 0, ram = 0, registers = 0, fiqs = 0, sleeps = 0, asleep_ns = 0;
    uint64_t budget_ns = 0, cycles = 0;  // the cycle budget's share of the time asleep; the ARM's cycles
    uint64_t timer_fiqs = 0, timer_delay = 0, timer_delay_max = 0;  // samples from a timer's wrap to its FIQ
    uint64_t timer_delays[7] = {};  // how many FIQs were that late: 0, 1, 2-3, 4-7, 8-15, 16-31, 32 or more samples
    uint64_t awake_ns = 0;          // the time the rest of a wait was waited out awake
    uint64_t ram_changes = 0, register_writes = 0, read_changes = 0;  // what kept it from sleeping
    uint64_t from = 0;  // the guest time counted from
};
Stats g_stats;
const bool g_stats_on = [] {
    const char* e = std::getenv("QILIN_SOUND_STATS");
    return e && *e && *e != '0';
}();
// With the stats: where in the driver (its instruction, a word each) the accesses that kept it
// awake were, for the report's busiest three.
uint32_t* const g_busy_at = g_stats_on ? new uint32_t[(arm::kRamMask + 1) / 4]() : nullptr;
void count_busy() {
    if (g_busy_at) ++g_busy_at[(arm::g_pc & arm::kRamMask) / 4];
}
void report_busiest(char* out, std::size_t n) {
    uint32_t best[3] = {}, count[3] = {};
    for (uint32_t i = 0; i < (arm::kRamMask + 1) / 4; ++i) {
        const uint32_t k = g_busy_at[i];
        if (!k) continue;
        g_busy_at[i] = 0;
        for (unsigned j = 0; j < 3; ++j) {
            if (k <= count[j]) continue;
            for (unsigned m = 2; m > j; --m) best[m] = best[m - 1], count[m] = count[m - 1];
            best[j] = i * 4, count[j] = k;
            break;
        }
    }
    std::snprintf(out, n, "%06X (%u), %06X (%u), %06X (%u)", best[0], count[0], best[1], count[1], best[2], count[2]);
}
void report_stats() {
    const uint64_t now = dreamcast::guest_ns();
    if (!g_stats.from) g_stats.from = now, g_stats.cycles = arm::g_cycles;
    if (now - g_stats.from < 10'000'000'000u) return;
    const double s = double(now - g_stats.from) / 1e9;
    uint32_t scieb = 0, mcieb = 0;
    {
        const std::lock_guard held(g_lock);
        scieb = g_scieb, mcieb = g_mcieb;
    }
    char busiest[96];
    report_busiest(busiest, sizeof busiest);
    const auto share = [](uint64_t part, uint64_t whole) { return whole ? double(part) / double(whole) * 100.0 : 0.0; };
    const uint64_t* const d = g_stats.timer_delays;
    const uint64_t n = g_stats.timer_fiqs;
    rt::log("sound CPU: %.0f polls, %.0f sound RAM and %.0f register accesses, %.0f FIQs and %.0f sleeps a second, "
            "asleep %.0f%% (%.0f%% of it the cycle budget's) and waiting awake %.1f%%, %.1f M ARM cycles a second; a "
            "timer's FIQ %.1f samples after its wrap, %.0f at most (0: %.0f%%, 1: %.0f%%, 2-3: %.0f%%, 4-7: %.0f%%, "
            "8-15: %.0f%%, 16-31: %.0f%%, more: %.0f%%), the host's lateness %.0f us; %.0f changing RAM stores, %.0f "
            "changing register stores and %.0f changed register reads a second, most at %s; SCIEB %03X, MCIEB %03X",
            double(g_stats.polls) / s, double(g_stats.ram) / s, double(g_stats.registers) / s, double(g_stats.fiqs) / s,
            double(g_stats.sleeps) / s, double(g_stats.asleep_ns) / 1e9 / s * 100.0, share(g_stats.budget_ns, g_stats.asleep_ns),
            double(g_stats.awake_ns) / 1e9 / s * 100.0, double(arm::g_cycles - g_stats.cycles) / 1e6 / s,
            n ? double(g_stats.timer_delay) / double(n) : 0.0, double(g_stats.timer_delay_max), share(d[0], n), share(d[1], n),
            share(d[2], n), share(d[3], n), share(d[4], n), share(d[5], n), share(d[6], n),
            double(g_lateness.estimate()) / 1e3, double(g_stats.ram_changes) / s,
            double(g_stats.register_writes) / s, double(g_stats.read_changes) / s, busiest, scieb, mcieb);
    g_stats = Stats{};
    g_stats.from = now;
    g_stats.cycles = arm::g_cycles;
}

// ---- the waits ----
// What wakes them: an SH-4 store to the sound CPU's registers, a reset; an idle wait also an SH-4
// store to sound RAM (aica.cpp's SoundCpu::ram_written). A sleep is at most kMaxSleep
// (sound_wait.hpp).
using sw::kMaxSleep;
using sw::kMinSleep;
sw::Waits g_waits;

void signal_sound_cpu() { g_waits.signal(sw::Waits::kRegisters); }

// An SH-4 store to sound RAM (or a DMA into it), after it is made. The ARM's own stores aren't
// signals (they reach here through the bus with QILIN_TRACE_BUS).
void sound_ram_written() {
    if (g_active_generation) return;
    g_waits.signal(sw::Waits::kRam);
}

// The guest time at which guest time was last found stopped (the settings menu; a test's frozen
// clock) during an awake wait, or kNever. Until it moves on, a wait sleeps and nothing is waited
// out awake: that would spin a core while nothing can come due.
uint64_t g_stalled_at = kNever;

// The rest of a wait, waited out awake without running the driver: until guest time `at_ns`, a
// signal, or the host's time for it (`until` ns) and a margin. False if guest time didn't get
// there in that time, because it stopped.
bool wait_awake(uint64_t at_ns, int64_t until, uint64_t seen, std::optional<uint64_t> seen_ram) {
    const auto give_up = std::chrono::steady_clock::now() + std::chrono::nanoseconds(until + 200'000);
    for (;;) {
        if (dreamcast::guest_ns() >= at_ns || g_waits.signalled(seen, seen_ram)) return true;
        if (std::chrono::steady_clock::now() > give_up) return false;
        std::this_thread::yield();
    }
}

// The first guest nanosecond of a sample.
uint64_t ns_at(uint64_t sample) {
    return sample / kRate * 1'000'000'000u + ((sample % kRate) * 1'000'000'000u + kRate - 1) / kRate;
}

// ---- the cycle budget (the ARM's thread only) ----
// The ARM's cycles a sample (512 at the chip's clock), or 0 for no budget.
const uint64_t g_cycles_per_sample = [] {
    double mhz = kArmMhz;
    if (const char* e = std::getenv("QILIN_SOUND_CPU_MHZ"); e && *e) mhz = std::atof(e);
    return mhz > 0 ? static_cast<uint64_t>(mhz * 1e6 / double(kRate) + 0.5) : uint64_t{0};
}();
constexpr uint64_t kAheadSamples = 44;     // how far the ARM's clock may run ahead: about 1 ms
constexpr uint64_t kCatchUpSamples = 882;  // how far behind it may be made up: 20 ms
uint64_t g_arm_clock = 0;   // the ARM's own time, in cycles from the first sample
uint64_t g_cycles_seen = 0; // arm::g_cycles at the last poll
// The ARM's clock brought up to the cycles counted since the last poll, at the chip's sample
// `now`: the samples it is ahead (0 if not).
uint64_t budget_ahead(uint64_t now) {
    if (!g_cycles_per_sample) return 0;
    const uint64_t spent = arm::g_cycles - g_cycles_seen;
    g_cycles_seen = arm::g_cycles;
    const uint64_t chip = now * g_cycles_per_sample, behind = kCatchUpSamples * g_cycles_per_sample;
    g_arm_clock = std::max(g_arm_clock, chip > behind ? chip - behind : uint64_t{0}) + spent;
    return g_arm_clock > chip ? (g_arm_clock - chip) / g_cycles_per_sample : 0;
}
// After an idle wait the ARM's clock is the chip's: it was waiting all that time.
void budget_waited(uint64_t now) {
    g_cycles_seen = arm::g_cycles;
    g_arm_clock = now * g_cycles_per_sample;
}

// The chip's sample the ARM's register accesses happen at (dreamcast::sound::set_access_time), so
// that the chip renders up to it rather than to whenever the host ran the ARM's thread: in an
// interrupt's handler the interrupt's own sample (a timer's wrap) and the handler's cycles since;
// in the main loop the ARM's clock under the cycle budget; without a budget the present. (The
// ARM's thread only.) The chip renders no further than the present, and nothing again: a stamp
// already rendered lands at the first sample not yet, as every access did before.
uint64_t g_fiq_sample = kNever;  // the sample of the interrupt being handled, or kNever
uint64_t g_fiq_cycles = 0;       // arm::g_cycles as it was taken
uint64_t access_sample() {
    if (g_fiq_sample != kNever)
        return g_fiq_sample + (g_cycles_per_sample ? (arm::g_cycles - g_fiq_cycles) / g_cycles_per_sample : 0);
    if (g_cycles_per_sample) return (g_arm_clock + (arm::g_cycles - g_cycles_seen)) / g_cycles_per_sample;
    return dreamcast::sound::kNow;
}
struct InHandler {
    explicit InHandler(uint64_t at) { g_fiq_sample = at, g_fiq_cycles = arm::g_cycles; }
    ~InHandler() { g_fiq_sample = kNever; }
    InHandler(const InHandler&) = delete;
    InHandler& operator=(const InHandler&) = delete;
};
struct AccessTime {
    AccessTime() { dreamcast::sound::set_access_time(access_sample()); }
    ~AccessTime() { dreamcast::sound::set_access_time(dreamcast::sound::kNow); }
    AccessTime(const AccessTime&) = delete;
    AccessTime& operator=(const AccessTime&) = delete;
};
// How far the mixer stays behind the present (dreamcast::sound::hold_back): room for a handler
// taken up to 3 ms late (the host's wake, a preempted thread) to key its channels at the wrap.
constexpr uint32_t kHoldBack = 132;

// ---- turns, in an exact run (clock.hpp) ----
// The ARM's thread and the guest's run one at a time: the ARM runs at the guest's steps, until it
// would wait, with the guest's time standing still; the guest goes on once it does.
std::mutex g_turn_lock;
std::condition_variable g_turn_changed;
bool g_arms_turn = false;
void set_turn(bool arms, bool wait_back) {
    std::unique_lock held(g_turn_lock);
    g_arms_turn = arms;
    g_turn_changed.notify_all();
    if (wait_back) g_turn_changed.wait(held, [&] { return g_arms_turn != arms; });
}
void wait_for_arms_turn() {
    std::unique_lock held(g_turn_lock);
    g_turn_changed.wait(held, [] { return g_arms_turn; });
}
void arms_step() {
    {
        const std::lock_guard held(g_lock);
        if (!g_worker_started || (g_reset & kResetBit)) return;
    }
    set_turn(true, true);
}

void poll(arm::Context& c) {
    if (dreamcast::sound::lock_wanted()) release_ram();
    if (g_stats_on) ++g_stats.polls, report_stats();
    check_reset();
    const uint32_t mode = c.control & 0x1Fu, sp = c.r[13] & arm::kRamMask;
    const bool main_loop = mode != arm::kFiq && mode != arm::kIrq;
    // The budget holds back the main loop only: an interrupt's handler runs on (its time is
    // counted, and paid back in the main loop). With FIQ masked there (start-up, a critical
    // section) only the budget applies: nothing can be taken.
    const bool budget = g_cycles_per_sample && main_loop, masked = c.control & arm::kFiqDisable;
    if (masked && !budget) return;
    if (main_loop && !masked) g_frame_top = std::max(g_frame_top, sp);
    // Round again after a budget's sleep: the ARM goes on only once the chip's samples have
    // caught it up (or an interrupt is due). An idle wait for an interrupt rounds too, until it is
    // taken: a sleep that ends early, then the rest awake.
    bool waiting = false;  // an idle wait under way
    // The poll counts once toward idling, not once a round: a driver held by its budget while the
    // chip's time stands still (the settings menu) would otherwise turn idle every 256 rounds. The
    // idle wait's end then gave the ARM's lead away, and it ran another millisecond of the chip's
    // cycles every quarter of a second, with the chip stopped.
    bool counted = false;
    for (;;) {
        unsigned level = 8;
        int64_t sleep_ns = 0, until = 0;
        uint64_t seen = 0, seen_ram = 0, at_ns = kNever, fiq_at = 0;
        bool idle = waiting, to_wait = false, for_interrupt = false, last = false;
        {
            const std::lock_guard held(g_lock);
            check_reset();
            const uint64_t now_ns = dreamcast::guest_ns(), now = dreamcast::samples_at(now_ns, kRate);
            tick(now);
            // (Through an idle wait the ARM's clock is the chip's: it was waiting all that time.)
            uint64_t ahead = 0;
            if (budget && waiting) budget_waited(now);
            else if (budget) ahead = budget_ahead(now);
            if (!masked && due(level)) {
                g_level = level, g_in_service = true;
                // When the interrupt came due: the earliest wrap of an enabled timer pending (another
                // source's moment isn't kept: now), not before its source was enabled or the last
                // handler's INTCLEAR.
                fiq_at = now;
                for (unsigned k = 0; k < 3; ++k)
                    if ((g_scipd & g_scieb & (1u << (6 + k))) && g_timer[k].wrapped < fiq_at) fiq_at = g_timer[k].wrapped;
                fiq_at = std::max({fiq_at, g_deliverable, std::min(g_cleared_at, now)});
                if (g_stats_on) {
                    const unsigned source = static_cast<unsigned>(std::countr_zero(g_scipd & g_scieb & 0x7FFu));
                    if (source >= 6 && source <= 8 && g_timer[source - 6].wrapped != kNever && now >= g_timer[source - 6].wrapped) {
                        const uint64_t delay = now - g_timer[source - 6].wrapped;
                        ++g_stats.timer_fiqs, g_stats.timer_delay += delay;
                        g_stats.timer_delay_max = std::max(g_stats.timer_delay_max, delay);
                        ++g_stats.timer_delays[std::min<std::size_t>(std::bit_width(delay), std::size(g_stats.timer_delays) - 1)];
                    }
                }
            } else {
                if (!idle && !masked && !std::exchange(counted, true) && ++g_idle >= kIdlePolls) {
                    idle = true;
                    g_idle = 0;
                    g_frame_top = main_loop ? sp : 0;
                }
                if (idle || ahead >= kAheadSamples) {
                    to_wait = true;
                    // An idle wait: until the next event (a timer wrap the driver may poll for, or
                    // an interrupt). The budget's: until the chip's samples catch the ARM up, or the
                    // next interrupt. A wait for an interrupt sleeps until the host's lateness before
                    // it and waits the rest out awake, without running the driver: the interrupt is
                    // then taken within a few microseconds of its sample, not up to the host timer's
                    // step after it (half a millisecond on Windows). The early wake is bounded, so
                    // the time spent awake is too.
                    // (None can be taken before the one in service ends with INTCLEAR.)
                    const uint64_t irq = masked || g_in_service ? kNever : samples_to_interrupt(now);
                    const uint64_t next = idle ? samples_to_next_event(now) : std::min(irq, ahead);
                    // Guest time stopped (the settings menu): nothing comes due, so nothing is
                    // waited out awake, and the sleeps are whole.
                    const bool stalled = now_ns == g_stalled_at;
                    const auto ns_until = [&](uint64_t samples) {
                        const uint64_t at = samples >= kNever - now ? kNever : ns_at(now + samples);
                        return at == kNever || at - now_ns > uint64_t(kMaxSleep) * 2 ? kMaxSleep * 2 : int64_t(at - now_ns);
                    };
                    const int64_t early = g_lateness.early();
                    // A wait whose own end comes first (the ARM caught up, a timer the driver may
                    // poll) but lies within the early wake of an interrupt is a wait for the
                    // interrupt: woken at its own end, as late as the host is, it would have passed it.
                    for_interrupt = !stalled && irq != kNever && ns_until(irq) <= ns_until(next) + early;
                    const uint64_t target = for_interrupt ? irq : next;
                    at_ns = target >= kNever - now ? kNever : ns_at(now + target);
                    until = ns_until(target);
                    sleep_ns = stalled ? kMaxSleep : sw::sleep_before(until, for_interrupt ? early : 0);
                    last = for_interrupt && until - early <= kMaxSleep;  // this wait reaches the interrupt
                    seen = g_waits.count(sw::Waits::kRegisters), seen_ram = g_waits.count(sw::Waits::kRam);
                }
            }
        }
        if (level != 8) {
            progress();
            if (g_stats_on) ++g_stats.fiqs;
            const InHandler in_handler(fiq_at);
            take_fiq(c);
            return;
        }
        if (!to_wait) return;
        release_ram();
        // An idle wait also ends at an SH-4 store to sound RAM (a command the driver waits for);
        // the budget's doesn't, as the chip would still be going round its loop.
        const std::optional<uint64_t> ram = idle ? std::optional<uint64_t>(seen_ram) : std::nullopt;
        bool reached = true;
        if (dreamcast::exact_time()) {
            const uint64_t end = std::min(at_ns, dreamcast::guest_ns() + uint64_t(kMaxSleep));
            do {
                set_turn(false, true);
                check_reset();
                reached = !g_waits.signalled(seen, ram);
            } while (reached && dreamcast::guest_ns() < end);
            if (!idle) continue;
            if (!reached || !for_interrupt) {
                if (g_cycles_per_sample) budget_waited(samples_now());
                return;
            }
            waiting = true;
            continue;
        }
        const auto start = std::chrono::steady_clock::now();
        if (sleep_ns) {
            reached = g_waits.sleep_for(sleep_ns, seen, ram);
            const int64_t slept = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
            if (reached) g_lateness.taken(sleep_ns, slept);
            if (g_stats_on) {
                ++g_stats.sleeps, g_stats.asleep_ns += static_cast<uint64_t>(slept);
                if (!idle) g_stats.budget_ns += static_cast<uint64_t>(slept);
            }
        } else {
            if (!wait_awake(at_ns, until, seen, ram)) g_stalled_at = dreamcast::guest_ns();
            reached = !g_waits.signalled(seen, ram);
            if (g_stats_on) {
                g_stats.awake_ns += static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count());
            }
        }
        check_reset();
        if (!idle) continue;
        // The driver goes on after a store, an event it may poll for, or a sleep that stopped
        // short of the interrupt (so it is never held more than about a millisecond); otherwise
        // the wait goes on to the interrupt.
        if (!reached || !(sleep_ns ? last : for_interrupt)) {
            if (g_cycles_per_sample) budget_waited(samples_now());
            return;
        }
        waiting = true;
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
        qilin::host::needed_thread(run).detach();
        g_worker_started = true;
    }
    g_wake.notify_one();
    signal_sound_cpu();
}

// The registers both sides see; anything else is the chip's register file.
bool access(uint32_t off, bool write, uint32_t& v, unsigned size) {
    const uint32_t lane = off & 3u;
    off &= ~3u;
    if (write && off == kDmaHi && lane == 0 && (v & kDmaStart) && !g_dma_reported.exchange(true)) {
        rt::log("%s: the sound chip's DMA was started (0x2880-0x288C: %08X); the port doesn't run it, nor raise its end "
                "interrupt", rt::app_name(), v);
    }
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
    const uint64_t now = samples_now();
    tick(now);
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
    const bool from_arm = g_active_generation != 0;
    if (off >= kTimer && off < kSciEb) {
        Timer& t = g_timer[(off - kTimer) / 4];
        const uint32_t value = merge(t.prescale << 8 | t.count, 0x7FFu);
        // (A store to the prescale's byte alone leaves the count as it runs.)
        if (mask & 0xFFu) write_count(t, value, from_arm && g_in_service, now);
        else t.prescale = value >> 8;
    } else if (off == kSciEb) {
        const uint32_t previous = g_scieb;
        g_scieb = merge(g_scieb, 0x7FFu);
        if (g_scieb & ~previous) g_deliverable = now;
    } else if (off == kSciPd) g_scipd |= v & kFromSh4;  // only the SH-4's interrupt can be raised by writing
    else if (off == kSciRe) {
        g_scipd &= ~v;
        for (unsigned k = 0; k < 3; ++k) {
            const uint32_t bit = 1u << (6 + k);
            if ((v & bit) && g_timer[k].owed) g_timer[k].owed = false, g_scipd |= bit;
        }
    } else if (off >= kSciLv && off < kMciEb) {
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
        if (v & 1u) {
            g_in_service = false, g_level = 0;
            if (from_arm) g_cleared_at = std::min(access_sample(), now);
        }
    }
    if (!from_arm) signal_sound_cpu();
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
    const AccessTime at;
    const uint32_t v = rt::bus_read(0x00700000u + off, n);
    if (g_last_read[off] != v) {
        g_last_read[off] = v;
        progress();
        if (g_stats_on) ++g_stats.read_changes, count_busy();
    }
    return v;
}
void reg_write(uint32_t off, uint32_t v, unsigned n) {
    if ((n != 1 && n != 2 && n != 4) || (off & (n - 1u))) arm::stop(arm::Stop::Unsupported, arm::g_pc, off);
    if (g_stats_on) ++g_stats.registers;
    bool changes = true;
    if (!has_effect(off, n)) {
        hold_ram();  // the register file is under the mixer's lock
        changes = std::memcmp(dreamcast::sound_registers() + off, &v, n) != 0;
    }
    release_ram();
    const BusHold held;
    check_reset();
    const AccessTime at;
    rt::bus_write(0x00700000u + off, v, n);
    if (!changes) return;
    progress();
    if (g_stats_on) ++g_stats.register_writes, count_busy();
}

void execute() {
    struct Release {
        ~Release() { release_ram(), g_context = nullptr; }
    } const release;
    arm::Context c;
    progress();
    g_frame_top = 0;
    g_context = &c;
    // A new start's clock is the chip's: it doesn't inherit a lead the last driver built up, nor
    // that driver's cycles since its last poll (it was held by them until the chip caught up).
    if (g_cycles_per_sample) budget_waited(samples_now());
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
            const auto released = [] {
                return !(g_reset & kResetBit) && g_active_generation != g_generation.load(std::memory_order_relaxed);
            };
            if (dreamcast::exact_time()) wait_for_arms_turn();
            std::unique_lock held(g_lock);
            if (dreamcast::exact_time() && !released()) {
                held.unlock();
                set_turn(false, false);
                continue;
            }
            g_wake.wait(held, released);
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
            uint8_t* const at = dreamcast::sound_ram() + off;
            // A store of what is there already (a flag cleared again) isn't progress, nor one to
            // the main loop's dead frames: a loop doing only those is waiting.
            if (std::memcmp(at, &value, size) == 0) return;
            std::memcpy(at, &value, size);
            if (in_dead_frames(off)) return;
            progress();
            if (g_stats_on) ++g_stats.ram_changes, count_busy();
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
            progress();
        };
    }
    arm::g_reg_read = reg_read;
    arm::g_reg_write = reg_write;
    arm::g_poll = poll;
    dreamcast::set_sound_cpu({access, sound_ram_written});
    dreamcast::sound::hold_back(kHoldBack);
    if (dreamcast::exact_time()) dreamcast::add_exact_step(arms_step);
}

Session::~Session() {
    // The worker is process-lifetime (it waits for the next reset release);
    // unhooking stops the chip from reaching it.
    dreamcast::set_sound_cpu({});
    dreamcast::sound::hold_back(0);
}

}  // namespace shinobi::sound_cpu
