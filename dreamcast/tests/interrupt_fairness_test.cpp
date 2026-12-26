// A slow host render inside the graphics interrupt must not continuously
// manufacture new vertical blanks before the game can update its world.
#include "clock.hpp"
#include "game.hpp"
#include "guest.hpp"
#include "interrupt_clock.hpp"
#include "interrupts.hpp"
#include <cstdio>

namespace {
uint64_t now = 20'000'000;
uint64_t blank_deadline = 0;
uint32_t pending = 0;
unsigned graphics = 0, presents = 0, inputs = 0;
bool slow = true;
bool level4 = false;
}
namespace qilin::rt {
void request_irq_poll() { g_irq_pending.store(true); }
}
namespace dreamcast {
uint64_t guest_ns() { return now; }
bool exact_time() { return false; }
void exact_start(uint32_t*) {}
void exact_poll() {}
void exact_grant(uint64_t) {}
void exact_expire() {}
void set_guest_clock_waker(void (*)()) {}
InterruptClock::InterruptClock(void (*interrupt)()) : interrupt_(interrupt) {}
InterruptClock::~InterruptClock() = default;
void InterruptClock::schedule(Source source, uint64_t deadline) {
    if (source == Source::blank) blank_deadline = deadline;
}
void InterruptClock::clock_changed() {}
void InterruptClock::sleep(const std::atomic<bool>&, uint64_t) {}
void InterruptClock::wake() {}
uint32_t pvr_register(uint32_t at) {
    if (at == 0x005F6900u) return pending;
    if (at == 0x005F6930u) return (1u << 3) | (1u << 4);
    if (at == 0x005F6920u && level4) return 1u << 20;
    return 0;
}
void raise_event(unsigned n) { pending |= 1u << n; qilin::rt::request_irq_poll(); }
bool timer_interrupts(qilin::rt::Context&, uint64_t&) { return false; }
namespace video {
void poll() {}
void vblank() { ++presents; }
}
namespace maple { void vblank() { ++inputs; } }
namespace game {
void graphics_interrupt(qilin::rt::Context& c) {
    ++graphics;
    pending = 0;
    if (!slow) return;
    // The console interrupt is masked while its handler calls a host render.
    const auto saved = c.sr;
    c.sr = (c.sr & ~0xF0u) | 0x60u;
    now += 20'000'000;
    qilin::rt::g_irq_pending.store(false);
    qilin::rt::g_irq_service(c);  // the next lifted backward branch polls
    c.sr = saved;
}
void system_bus_interrupt(qilin::rt::Context& c) {
    pending &= ~(1u << 20);
    const auto saved = c.sr;
    c.sr = (c.sr & ~0xF0u) | 0x40u;
    now += 20'000'000;
    qilin::rt::g_irq_service(c);
    c.sr = saved;
}
}
}
int main() {
    unsigned failures = 0;
    const auto check = [&](bool ok, const char* what) {
        if (!ok) ++failures, std::fprintf(stderr, "interrupt_fairness_test: %s\n", what);
    };
    dreamcast::start_interrupts();
    qilin::rt::Context c;
    // A running game, unmasked. The Shinobi-lifted family's context starts at
    // reset's IMASK 15 (Toy Commander's at 0), which would hold every event.
    c.sr &= ~0xF0u;
    qilin::rt::g_irq_pending.store(false);
    qilin::rt::g_irq_service(c);
    check(graphics == 1 && presents == 1 && inputs == 1,
          "one slow render returns to the world update instead of handling 64 new blanks");
    check(blank_deadline > now, "refreshes missed inside the slow handler are coalesced to a future deadline");
    slow = false;
    const auto before = graphics;
    qilin::rt::g_irq_service(c);
    check(graphics == before && presents == 1, "immediate next poll leaves time for world logic instead of another render");
    for (unsigned i = 0; i < 5; ++i) {
        now += 1'000'000;
        qilin::rt::g_irq_service(c);
    }
    check(graphics == before, "a short interrupted game loop can finish before the next refresh");
    now = blank_deadline + 1;
    qilin::rt::g_irq_service(c);
    check(graphics == before + 1 && presents == 2, "the next scheduled refresh still delivers its event");
    now += 20'000'000;
    c.sr = (c.sr & ~0xF0u) | 0x60u;
    const auto masked = graphics;
    qilin::rt::g_irq_service(c);
    check(graphics == masked && pending && qilin::rt::g_irq_waiting,
          "a top-level poll still latches events while the guest masks them");
    c.sr &= ~0xF0u;
    qilin::rt::g_irq_service(c);
    check(graphics == masked + 1 && pending == 0, "unmasking delivers held events without another blank");
    level4 = true;
    pending = 1u << 20;
    const auto before_level4 = graphics;
    qilin::rt::g_irq_service(c);
    check(graphics == before_level4 + 1, "graphics can still pre-empt the lower-priority system bus handler");
    return failures ? 1 : 0;
}
