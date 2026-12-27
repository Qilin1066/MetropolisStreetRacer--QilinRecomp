#include "interrupts.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <optional>

#include "clock.hpp"
#include "game.hpp"
#include "guest.hpp"
#include "interrupt_clock.hpp"
#include "maple.hpp"
#include "pvr.hpp"
#include "sh4.hpp"
#include "video.hpp"
#include "system.hpp"

namespace dreamcast {

namespace rt = qilin::rt;

namespace {

// VGA timing: 525 lines a frame, 60 frames a second; the vertical blank
// begins after line 480 (normal event 3) and ends at the frame's start
// (normal event 4). A game's port may ask for another rate (set_blank_rate):
// Unlimited mode uses a 1 ms blank period. Otherwise the schedule follows
// the requested guest refresh, independent of how long the host last took.
std::atomic<uint64_t> g_blank_ns{16'666'667};
std::atomic<bool> g_count_idle{false};
std::atomic<uint64_t> g_idle_ns{0};
uint64_t g_period = 16'666'667;
uint64_t g_next_blank = g_period;
std::optional<InterruptClock> g_clock;  // none in an exact run: every poll looks
void wake_at(InterruptClock::Source source, uint64_t deadline) {
    if (g_clock) g_clock->schedule(source, deadline);
}
unsigned g_graphics_depth = 0;  // guest execution is serial, including native guest-thread handoffs

struct GraphicsPass {
    GraphicsPass() { ++g_graphics_depth; }
    ~GraphicsPass() {
        --g_graphics_depth;
        if (g_graphics_depth) return;
        // Host work in the handler can consume multiple refresh intervals.
        // Coalesce those missed blanks into the one just serviced and re-arm
        // at the next future refresh. Immediately requesting another overdue
        // blank can starve a short loop in the interrupted game function too.
        const auto now = guest_ns();
        const auto period = g_blank_ns.load(std::memory_order_relaxed);
        if (period != g_period) {
            g_period = period;
            g_next_blank = now + period;
        } else if (now >= g_next_blank) {
            g_next_blank = now + period - (now - g_next_blank) % period;
        }
        wake_at(InterruptClock::Source::blank, g_next_blank);
    }
};

// The level-6 interrupt: the graphics chip's and the system bus's events
// enabled in IML6 (normal 0x005F6930, external 0x005F6934, errors
// 0x005F6938). Kamui 2's handler takes one event per call and acknowledges it.
uint32_t level6_pending() {
    return (pvr_register(0x005F6900u) & pvr_register(0x005F6930u)) | (pvr_register(0x005F6904u) & pvr_register(0x005F6934u)) |
           (pvr_register(0x005F6908u) & pvr_register(0x005F6938u));
}

void raise_blanks() {
    const uint64_t now = guest_ns();
    const uint64_t period = g_blank_ns.load(std::memory_order_relaxed);
    if (period != g_period) {
        g_period = period;
        g_next_blank = now + period;
    }
    const bool due = now >= g_next_blank;
    if (due) g_next_blank = now + period - (now - g_next_blank) % period;
    wake_at(InterruptClock::Source::blank, g_next_blank);
    if (!due) return;
    // Blanks missed during a host stall coalesce into one interrupt.
    raise_event(3);
    raise_event(4);
    video::poll();  // Maple samples the current host input, before presentation can wait.
    maple::vblank();
    video::vblank();
}

// The level-4 interrupt: the system bus's normal, external and error events
// enabled in IML4 (0x005F6920, 0x005F6924, 0x005F6928). Each stays asserted
// until the game's handler acknowledges it, so the handler runs again while
// any is left. Returns whether one was held back by IMASK.
bool level4(rt::Context& c) {
    for (int n = 0; n < 64; ++n) {
        const uint32_t normal = pvr_register(0x005F6900u) & pvr_register(0x005F6920u);
        const uint32_t external = pvr_register(0x005F6904u) & pvr_register(0x005F6924u);
        const uint32_t errors = pvr_register(0x005F6908u) & pvr_register(0x005F6928u);
        if (!(normal | external | errors)) return false;
        if (((c.sr >> 4) & 15u) >= 4) return true;
        game::system_bus_interrupt(c);
    }
    return false;
}

void service(rt::Context& c) {
    if (exact_time()) {
        rt::g_irq_pending.store(true, std::memory_order_relaxed);  // the next poll too, a handler's own included
        exact_poll();
    }
    // Native rendering/presentation can take longer than a refresh. A poll
    // inside the guest handler must not introduce another blank and keep the
    // outer handler draining new renders while the world's update is starved.
    // Existing events and their priorities/masks are still handled below.
    if (!g_graphics_depth) raise_blanks();
    if (c.sr & rt::kSrBl) {
        rt::g_irq_waiting = true;
        return;
    }
    rt::g_irq_waiting = false;
    for (int n = 0; n < 64 && level6_pending(); ++n) {
        if (((c.sr >> 4) & 15u) >= 6) {
            rt::g_irq_waiting = true;
            break;
        }
        GraphicsPass pass;
        game::graphics_interrupt(c);
    }
    // Level 6 first, as the console's priorities have it; then level 4; then the timers.
    if (level4(c)) rt::g_irq_waiting = true;
    uint64_t next_timer = InterruptClock::no_deadline;
    if (timer_interrupts(c, next_timer)) rt::g_irq_waiting = true;
    wake_at(InterruptClock::Source::timer, next_timer);
    // (Something held back by IMASK expires the grant as IMASK goes down, set_sr.)
    if (exact_time()) exact_grant(g_graphics_depth ? next_timer : std::min(next_timer, g_next_blank));
}

}  // namespace

void set_blank_rate(double hz) {
    const auto period = hz > 0 && std::isfinite(hz)
        ? static_cast<uint64_t>(std::clamp(1e9 / hz, 1.0, 1.0e12) + 0.5) : 1'000'000u;
    if (g_blank_ns.exchange(period, std::memory_order_relaxed) != period) interrupt_pending();
}

void count_idle(bool on) { g_count_idle.store(on, std::memory_order_relaxed); }
uint64_t idle_ns() { return g_idle_ns.load(std::memory_order_relaxed); }

double blank_rate() { return 1e9 / static_cast<double>(g_blank_ns.load(std::memory_order_relaxed)); }

void interrupt_pending() { rt::request_irq_poll(); }

void start_interrupts() {
    if (exact_time()) {
        exact_start(&rt::g_exact_left);
        rt::g_exact_expire = exact_expire;
    } else {
        g_clock.emplace(interrupt_pending);
        set_guest_clock_waker([] { g_clock->clock_changed(); });
        rt::g_sleep_idle = [] {
            const uint64_t period = g_blank_ns.load(std::memory_order_relaxed);
            if (!g_count_idle.load(std::memory_order_relaxed)) {
                g_clock->sleep(rt::g_irq_pending, period);
                return;
            }
            const auto from = std::chrono::steady_clock::now();
            g_clock->sleep(rt::g_irq_pending, period);
            const auto slept = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - from);
            g_idle_ns.fetch_add(uint64_t(slept.count()), std::memory_order_relaxed);
        };
        rt::g_wake_idle = [] { g_clock->wake(); };
    }
    rt::g_irq_service = service;
    interrupt_pending();  // publish the first deadlines on the guest thread
}

}  // namespace dreamcast
