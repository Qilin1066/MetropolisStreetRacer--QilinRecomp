// The timer unit, from the SH-4's description of it: three 32-bit
// down-counters (TCNT0-2), each reloaded from its constant (TCOR) when it
// underflows, which sets UNF (bit 8) in its control register (TCR), whose
// bits 2-0 (TPSC) pick the count rate from the peripheral clock, Pφ (50 MHz
// on the Dreamcast): /4, /16, /64, /256, /1024. TSTR's bits 0-2 start them.
// Counting and underflow interrupts follow the guest clock. The Dreamcast
// has no RTC or external clock connected to the TMU's inputs.
#include "sh4.hpp"

#include <algorithm>

#include "bus.hpp"
#include "clock.hpp"
#include "game.hpp"
#include "guest.hpp"

namespace dreamcast {

namespace rt = qilin::rt;

namespace {

constexpr uint32_t kBase = 0xFFD80000u;
constexpr uint64_t kPeripheralHz = 50'000'000u;

struct Timer {
    uint32_t tcor = 0xFFFFFFFFu, tcr = 0;
    uint32_t count = 0xFFFFFFFFu;  // TCNT when counting (re)started
    uint64_t since = 0;            // guest ns then
    bool underflowed = false;
};
Timer g_timer[3];
uint8_t g_tocr = 0, g_tstr = 0;

// A peripheral cycle is exactly 20 ns. Divide time by the prescaled period
// so the fractional Hz at /1024 isn't truncated over long runs.
uint64_t tick_ns(const Timer& t) {
    constexpr uint64_t peripheral_tick_ns = 1'000'000'000u / kPeripheralHz;
    static constexpr uint32_t divisors[] = {4, 16, 64, 256, 1024, 0, 0, 0};
    return peripheral_tick_ns * divisors[t.tcr & 7u];
}

// The counter now, and whether it has underflowed since it was set.
uint32_t current(int n, uint64_t now) {
    Timer& t = g_timer[n];
    if (!(g_tstr & (1u << n))) return t.count;
    const uint64_t period_ns = tick_ns(t);
    if (!period_ns) return t.count;
    const uint64_t elapsed = (now - t.since) / period_ns;
    if (elapsed <= t.count) return t.count - static_cast<uint32_t>(elapsed);
    t.underflowed = true;
    const uint64_t period = uint64_t(t.tcor) + 1, e = elapsed - t.count - 1;
    // Commit the wrap to the counter without losing its prescaler phase.
    // Acknowledging UNF must not let a later read rediscover this same wrap.
    t.count = t.tcor - static_cast<uint32_t>(e % period);
    t.since += elapsed * period_ns;
    return t.count;
}
// Restart counting from the current value (on any change of how it counts).
void rebase(int n, uint64_t now) {
    g_timer[n].count = current(n, now);
    g_timer[n].since = now;
}

[[noreturn]] void unsupported(uint32_t a, uint32_t v) { throw rt::Stop{rt::Stop::Unsupported, 0, (a & 0xFFu) << 24 | (v & 0xFFFFFFu)}; }

constexpr unsigned tmu_width(uint32_t off) {
    if (off == 0 || off == 4) return 1;
    if (off == 0x2C) return 4;
    if (off < 8 || off > 0x2C || (off & 3u)) return 0;
    return (off - 8) % 12 == 8 ? 2 : 4;
}

uint32_t read(uint32_t a, unsigned width) {
    const uint32_t off = a & 0x3Fu;
    if (width != tmu_width(off)) unsupported(a, 0);
    if (off == 0x00) return g_tocr;
    if (off == 0x04) return g_tstr;
    if (off == 0x2C) return 0;  // no capture input is connected
    if (off >= 0x08 && off < 0x2C) {
        const int n = static_cast<int>((off - 0x08) / 12);
        switch ((off - 0x08) % 12) {
        case 0: return g_timer[n].tcor;
        case 4: return current(n, guest_ns());
        case 8: {
            (void)current(n, guest_ns());
            return (g_timer[n].tcr & ~0x100u) | (g_timer[n].underflowed ? 0x100u : 0u);
        }
        }
    }
    unsupported(a, 0);
}

void write(uint32_t a, uint32_t v, unsigned width) {
    const uint32_t off = a & 0x3Fu;
    if (width != tmu_width(off)) unsupported(a, v);
    if (off == 0x2C) return;  // TCPR2 is read-only
    if (off == 0x00) {
        g_tocr = static_cast<uint8_t>(v & 1u);  // only TCOE is implemented by the register
        return;
    }
    if (off == 0x04) {
        const uint64_t now = guest_ns();
        for (int n = 0; n < 3; ++n)
            if ((v ^ g_tstr) & (1u << n)) rebase(n, now);
        const auto started = static_cast<uint8_t>(v & 7u);
        const bool changed = started != g_tstr;
        g_tstr = started;
        if (changed) rt::request_irq_poll();
        return;
    }
    if (off >= 0x08 && off < 0x2C) {
        const int n = static_cast<int>((off - 0x08) / 12);
        Timer& t = g_timer[n];
        switch ((off - 0x08) % 12) {
        case 0:
            if (t.tcor != v) {
                (void)current(n, guest_ns());
                t.tcor = v;
                if ((g_tstr & (1u << n)) && (t.tcr & 0x20u)) rt::request_irq_poll();
            }
            return;
        case 4: {
            const uint64_t now = guest_ns();
            (void)current(n, now);  // a count write doesn't acknowledge an underflow
            t.count = v;
            t.since = now;
            if ((g_tstr & (1u << n)) && (t.tcr & 0x20u)) rt::request_irq_poll();
            return;
        }
        case 8: {
            if ((v & 7u) == 5) unsupported(a, v);  // reserved clock selection
            const uint32_t previous = t.tcr;
            const uint64_t now = guest_ns();
            if ((v ^ previous) & 7u) rebase(n, now);
            else (void)current(n, now);
            t.tcr = v & (n == 2 ? 0xFFu : 0x3Fu);  // capture control is reserved on channels 0 and 1
            if (!(v & 0x100u)) t.underflowed = false;
            if ((previous | t.tcr) & 0x20u) rt::request_irq_poll();
            return;
        }
        }
    }
    unsupported(a, v);
}

// The DMA controller (DMAC), 0xFFA00000: four channels of SAR, DAR, DMATCR
// and CHCR, 16 bytes apart, and DMAOR at 0x40. Only channel 2 is used, by
// Kamui 2, in the one way the Dreamcast uses it: from RAM to the graphics
// chip in 32-byte blocks, started by the system bus's C2DST (pvr.cpp). The
// system bus performs the transfer and signals completion here.
constexpr uint32_t kDmacBase = 0xFFA00000u;
uint32_t g_dmac[0x44 / 4], g_dmac_observed_flags[0x44 / 4];

constexpr uint32_t dmac_flags(uint32_t off) {
    if (off == 0x40u) return 0x6u;  // DMAOR.AE and DMAOR.NMIF
    if ((off & 0xFu) == 0xCu) return 0x2u;  // CHCR.TE
    return 0;
}

uint32_t dmac_read(uint32_t a, unsigned n) {
    if (n != 4 || (a & 3u)) unsupported(a, 0);
    const uint32_t off = a & 0x7Fu, index = off / 4;
    const uint32_t value = g_dmac[index];
    g_dmac_observed_flags[index] |= value & dmac_flags(off);
    return value;
}
void dmac_write(uint32_t a, uint32_t v, unsigned n) {
    if (n != 4 || (a & 3u)) unsupported(a, v);
    const uint32_t off = a & 0x7Fu;
    // Channels 0, 1 and 3 are never started by the code: one being enabled is new.
    if (off < 0x40 && (off & 0xFu) == 0xCu && off != 0x2Cu && (v & 1u)) unsupported(a, v);
    if ((off & 0xFu) == 0x8u) v &= 0x00FFFFFFu;  // 24-bit DMATCR
    const uint32_t index = off / 4, flags = dmac_flags(off);
    // Hardware sets these flags. A guest can clear a flag after reading it set.
    const uint32_t clear = g_dmac_observed_flags[index] & ~v;
    g_dmac[index] = (v & ~flags) | (g_dmac[index] & flags & ~clear);
    g_dmac_observed_flags[index] &= ~clear;
}

// The operand cache's address array (0xF4000000-0xF4FFFFFF): code writes
// a line's tag with U = V = 0 to invalidate it (the movie player clears the
// whole cache that way after a DMA into memory), and reads tags to find dirty
// lines to write back (Metropolis Street Racer's libraries, 0x8C122C5C). The
// port has no cache, memory always holds what was written: a read finds no
// line valid (0), and a write, whatever its tag, has nothing to do. Anything
// but a longword stops.
uint32_t oc_address_read(uint32_t a, unsigned n) {
    if (n != 4) unsupported(a, 0);
    return 0;
}
void oc_address_write(uint32_t a, uint32_t v, unsigned n) {
    if (n != 4) unsupported(a, v);
}

}  // namespace

bool timer_interrupts(rt::Context& c, uint64_t& next_deadline) {
    const uint64_t other_deadline = next_deadline;
    uint32_t handled = 0;
    for (;;) {
        next_deadline = other_deadline;
        const uint32_t ipra = rt::bus_read(0xFFD00004u, 2), mask = (c.sr >> 4) & 15u;
        const uint64_t now = guest_ns();
        bool held = false;
        int selected = -1;
        uint32_t priority = mask;
        for (int n = 0; n < 3; ++n) {
            Timer& t = g_timer[n];
            const uint32_t level = (ipra >> (12 - 4 * n)) & 15u;
            if (!level || !(t.tcr & 0x20u)) continue;
            (void)current(n, now);
            if (t.underflowed) {
                if (level <= mask) {
                    held = true;
                    continue;
                }
                if (level > priority && !(handled & (1u << n))) {
                    selected = n;
                    priority = level;
                }
            }
            // A stopped or unclocked counter can still have a latched underflow.
            const uint64_t period = tick_ns(t);
            if (!t.underflowed && (!(g_tstr & (1u << n)) || !period)) continue;
            const uint64_t due = t.underflowed ? now + 1'000'000u : t.since + (uint64_t{t.count} + 1u) * period;
            next_deadline = std::min(next_deadline, due);
        }
        if (selected == -1) return held;
        handled |= 1u << selected;  // retry a still-pending source on the next poll
        game::timer_interrupt(c, 0x400u + 0x20u * static_cast<uint32_t>(selected));
        // A guest handler may change the interrupt priorities or the timers.
    }
}

void map_sh4_peripherals() {
    rt::map({0xF4000000u, 0xF5000000u, "SH-4 operand cache address array", oc_address_read, oc_address_write});
    rt::map({kBase, kBase + 0x30u, "SH-4 timer unit", read, write});
    rt::map({0x1FD80000u, 0x1FD80030u, "SH-4 timer unit (area 7)", read, write});
    rt::map({kDmacBase, kDmacBase + 0x44u, "SH-4 DMA controller", dmac_read, dmac_write});
    rt::map({0x1FA00000u, 0x1FA00044u, "SH-4 DMA controller (area 7)", dmac_read, dmac_write});
}

Dma2 dma_channel2() { return {g_dmac[0x20 / 4], g_dmac[0x28 / 4], g_dmac[0x2C / 4], g_dmac[0x40 / 4]}; }

void end_dma_channel2(uint32_t bytes) {
    g_dmac[0x20 / 4] = dma_channel2().source_at(bytes);
    g_dmac[0x28 / 4] = 0;       // DMATCR2: nothing left
    g_dmac[0x2C / 4] |= 2u;     // CHCR2.TE: transfer ended
    g_dmac_observed_flags[0x2C / 4] &= ~2u;
}

void start_free_running_timer0() {
    write(kBase + 0x00, 0, 1);
    write(kBase + 0x04, g_tstr & ~1u, 1);
    write(kBase + 0x10, 2, 2);
    write(kBase + 0x08, 0xFFFFFFFFu, 4);
    write(kBase + 0x0C, 0xFFFFFFFFu, 4);
    write(kBase + 0x04, g_tstr | 1u, 1);
}

uint32_t timer0_count() { return current(0, guest_ns()); }

}  // namespace dreamcast
