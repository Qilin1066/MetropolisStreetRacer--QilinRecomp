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
// wakes it, waking early by the host's usual lateness and polling the rest. A timer reload in the interrupt's handler
// counts from the wrap, as the chip's handler runs within a sample of it, so a late wake or a
// preempted thread doesn't stretch the driver's tick.
//
// The cycle budget: the driver runs no faster than the chip's ARM7 could. Each poll adds the
// cycles the lifted code has counted since the last (arm_guest.hpp: an instruction or a data
// access at sound RAM's 4-clock cycle, at 22.5792 MHz, 512 a sample) to the ARM's own clock; once
// that is a millisecond ahead of the chip's samples the thread sleeps until they catch up, or
// until the next timer wrap or sample interrupt, whichever is first. The interrupts are still
// taken at their samples (a poll takes a due one whatever the budget), so the timers and FIQ keep
// their timing; only a loop that goes round faster than the chip could (the drivers' rounds of
// the 64 channels) is slowed to the chip's pace. An ARM clock fallen behind (a late wake, a
// preempted thread) catches up by at most 20 ms. QILIN_SOUND_CPU_MHZ sets the clock (0: no budget).
#include "sound_cpu.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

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

// The samples until the next interrupt the chip raises by itself: a timer's wrap, or the next
// sample's while the sound CPU takes that one.
uint64_t samples_to_next_event(uint64_t now) {
    if ((g_scieb & kSampleInterval) && !(g_scipd & kSampleInterval)) return 1;
    uint64_t best = UINT64_MAX;
    for (const Timer& t : g_timer) {
        const uint64_t per = uint64_t{1} << t.prescale;
        const uint64_t into = now & (per - 1);
        best = std::min(best, (0x100u - t.count) * per - into);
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

// QILIN_SOUND_STATS: the driver's polls, accesses and interrupts every 10 s of guest time (the
// ARM's thread only: its own counts, no locks).
struct Stats {
    uint64_t polls = 0, ram = 0, registers = 0, fiqs = 0, sleeps = 0, asleep_ns = 0;
    uint64_t budget_ns = 0, cycles = 0;  // the cycle budget's share of the time asleep; the ARM's cycles
    uint64_t timer_fiqs = 0, timer_delay = 0, timer_delay_max = 0;  // samples from a timer's wrap to its FIQ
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
    rt::log("sound CPU: %.0f polls, %.0f sound RAM and %.0f register accesses, %.0f FIQs and %.0f sleeps a second, "
            "asleep %.0f%% (%.0f%% of it the cycle budget's, %.1f M ARM cycles a second; a timer's FIQ %.1f samples after "
            "its wrap, %.0f at most); %.0f changing RAM stores, %.0f changing register stores and %.0f changed register "
            "reads a second, most at %s; SCIEB %03X, MCIEB %03X",
            double(g_stats.polls) / s, double(g_stats.ram) / s, double(g_stats.registers) / s, double(g_stats.fiqs) / s,
            double(g_stats.sleeps) / s, double(g_stats.asleep_ns) / 1e9 / s * 100.0,
            g_stats.asleep_ns ? double(g_stats.budget_ns) / double(g_stats.asleep_ns) * 100.0 : 0.0,
            double(arm::g_cycles - g_stats.cycles) / 1e6 / s,
            g_stats.timer_fiqs ? double(g_stats.timer_delay) / double(g_stats.timer_fiqs) : 0.0, double(g_stats.timer_delay_max),
            double(g_stats.ram_changes) / s,
            double(g_stats.register_writes) / s, double(g_stats.read_changes) / s, busiest, scieb, mcieb);
    g_stats = Stats{};
    g_stats.from = now;
    g_stats.cycles = arm::g_cycles;
}

// ---- the waits ----
// What wakes them: an SH-4 store to the sound CPU's registers, a reset; an idle wait also an SH-4
// store to sound RAM (aica.cpp's SoundCpu::ram_written). A wait is at most kMaxSleep.
constexpr int64_t kMaxSleep = 1'000'000, kMinSleep = 50'000;  // ns
std::atomic<uint64_t> g_signals{0};      // SH-4 register stores and resets
std::atomic<uint64_t> g_ram_signals{0};  // SH-4 sound RAM stores
// 0 awake; kWakeOnRegisters asleep until a register store; kWakeOnRam until any store.
constexpr int kWakeOnRegisters = 1, kWakeOnRam = 2;
std::atomic<int> g_sleeping{0};
#if defined(_WIN32)
HANDLE g_signal_event = nullptr;  // auto-reset; made by the first Session
#else
std::mutex g_sleep_lock;
std::condition_variable g_sleep_wake;
#endif

// Wakes the sleeper if it waits for this kind of store: only the first store of a burst signals.
void wake_sleeper(int kind) {
    int sleeping = g_sleeping.load();
    if (sleeping < kind || !g_sleeping.compare_exchange_strong(sleeping, 0)) return;
#if defined(_WIN32)
    SetEvent(g_signal_event);
#else
    { const std::lock_guard held(g_sleep_lock); }
    g_sleep_wake.notify_one();
#endif
}

void signal_sound_cpu() {
    g_signals.fetch_add(1);
    wake_sleeper(kWakeOnRegisters);
}

// An SH-4 store to sound RAM (or a DMA into it), after it is made. The ARM's own stores aren't
// signals (they reach here through the bus with QILIN_TRACE_BUS).
void sound_ram_written() {
    if (g_active_generation) return;
    g_ram_signals.fetch_add(1);
    wake_sleeper(kWakeOnRam);
}

// Sleeps for `ns` unless signalled after `seen` (and with `seen_ram`, a sound RAM store after it)
// was read; true if the whole time passed.
bool sleep_for(int64_t ns, uint64_t seen, std::optional<uint64_t> seen_ram) {
    const auto signalled = [&] { return g_signals.load() != seen || (seen_ram && g_ram_signals.load() != *seen_ram); };
    g_sleeping.store(seen_ram ? kWakeOnRam : kWakeOnRegisters);
    bool timed_out = false;
    if (!signalled()) {
#if defined(_WIN32)
        // The system's default timer ticks every 15.6 ms; the high-resolution one (Windows 10
        // 1803 on) about every 0.5 ms.
        static thread_local HANDLE timer = [] {
            HANDLE t = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002u /* HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
            return t ? t : CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
        }();
        LARGE_INTEGER due;
        due.QuadPart = -static_cast<LONGLONG>(ns / 100);
        if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
            HANDLE handles[2] = {g_signal_event, timer};
            timed_out = WaitForMultipleObjects(2, handles, FALSE, INFINITE) == WAIT_OBJECT_0 + 1;
        } else {
            timed_out = WaitForSingleObject(g_signal_event, 1) == WAIT_TIMEOUT;
        }
#else
        std::unique_lock held(g_sleep_lock);
        timed_out = !g_sleep_wake.wait_for(held, std::chrono::nanoseconds(ns), signalled);
#endif
    }
    g_sleeping.store(0);
    return timed_out;
}

// The host's lateness waking from a timed wait, a running average (ns): waits end this much
// early, and the rest is polled.
int64_t g_lateness = 200'000;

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
    // caught it up (or an interrupt is due).
    for (;;) {
        unsigned level = 8;
        int64_t sleep_ns = 0;
        uint64_t seen = 0, seen_ram = 0;
        bool idle = false, budget_held = false;
        {
            const std::lock_guard held(g_lock);
            check_reset();
            const uint64_t now_ns = dreamcast::guest_ns(), now = dreamcast::samples_at(now_ns, kRate);
            tick(now);
            const uint64_t ahead = budget ? budget_ahead(now) : 0;
            if (!masked && due(level)) {
                g_level = level, g_in_service = true;
                if (g_stats_on) {
                    const unsigned source = static_cast<unsigned>(std::countr_zero(g_scipd & g_scieb & 0x7FFu));
                    if (source >= 6 && source <= 8 && g_timer[source - 6].wrapped != kNever && now >= g_timer[source - 6].wrapped) {
                        const uint64_t delay = now - g_timer[source - 6].wrapped;
                        ++g_stats.timer_fiqs, g_stats.timer_delay += delay;
                        g_stats.timer_delay_max = std::max(g_stats.timer_delay_max, delay);
                    }
                }
            } else if (idle = !masked && ++g_idle >= kIdlePolls; idle || ahead >= kAheadSamples) {
                uint64_t next = masked ? kNever : samples_to_next_event(now);
                budget_held = !idle;
                if (idle) {
                    g_idle = 0;
                    g_frame_top = main_loop ? sp : 0;
                } else {
                    // The budget: until the chip's samples catch the ARM up, or the next interrupt.
                    // This wait doesn't wake early to poll the rest, as an idle one does: that
                    // would be time spent running the driver ahead of the chip, or a core spent
                    // spinning. A late wake leaves the ARM to catch up, and the interrupt to be
                    // taken that much later (its timer's reload still counts from the wrap).
                    next = std::min(next, ahead);
                }
                const uint64_t at_ns = next >= kNever - now ? kNever : ns_at(now + next);
                const int64_t until = at_ns - now_ns > uint64_t(kMaxSleep) * 2 ? kMaxSleep * 2 : int64_t(at_ns - now_ns);
                sleep_ns = std::min(idle ? until - g_lateness - g_lateness / 2 : until, kMaxSleep);
                seen = g_signals.load(), seen_ram = g_ram_signals.load();
            }
        }
        if (level != 8) {
            progress();
            if (g_stats_on) ++g_stats.fiqs;
            take_fiq(c);
            return;
        }
        if (sleep_ns < kMinSleep) {
            if (idle || !budget_held) return;
            // Over its budget, and within kMinSleep of the next interrupt: that is waited out
            // here, not spent running the driver ahead of the chip.
            release_ram();
            std::this_thread::yield();
            continue;
        }
        release_ram();
        const auto start = std::chrono::steady_clock::now();
        // An idle wait also ends at an SH-4 store to sound RAM (a command the driver waits for);
        // the budget's doesn't, as the chip would still be going round its loop.
        const bool timed_out = sleep_for(sleep_ns, seen, idle ? std::optional<uint64_t>(seen_ram) : std::nullopt);
        const int64_t slept = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
        if (timed_out) {
            g_lateness += (std::clamp<int64_t>(slept - sleep_ns, 0, 4'000'000) - g_lateness) / 8;
        }
        if (g_stats_on) {
            ++g_stats.sleeps, g_stats.asleep_ns += static_cast<uint64_t>(slept);
            if (!idle) g_stats.budget_ns += static_cast<uint64_t>(slept);
        }
        check_reset();
        if (idle) {
            if (g_cycles_per_sample) budget_waited(samples_now());
            return;
        }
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
        if (v & 1u) g_in_service = false, g_level = 0;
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
#if defined(_WIN32)
    if (!g_signal_event) g_signal_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
#endif
    arm::g_reg_read = reg_read;
    arm::g_reg_write = reg_write;
    arm::g_poll = poll;
    dreamcast::set_sound_cpu({access, sound_ram_written});
}

Session::~Session() {
    // The worker is process-lifetime (it waits for the next reset release);
    // unhooking stops the chip from reaching it.
    dreamcast::set_sound_cpu({});
}

}  // namespace shinobi::sound_cpu
