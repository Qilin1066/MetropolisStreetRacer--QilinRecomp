// The SH-4's on-chip peripherals that lifted code programs directly: the
// timer unit (TMU), at 0xFFD80000, and the DMA controller (DMAC), at
// 0xFFA00000. (The store queues and QACR are the bus's.)
#pragma once

#include <cstdint>

#include "guest.hpp"

namespace dreamcast {

void map_sh4_peripherals();

// The timer unit's underflow interrupts (TUNI0-2, INTEVT 0x400/0x420/0x440,
// priorities in IPRA), for the interrupt service: each channel counting with
// UNIE set and underflowed is taken if its priority is above IMASK. Returns
// whether one was held back by IMASK. Reduces next_deadline to the earliest
// future timer interrupt in guest nanoseconds.
bool timer_interrupts(qilin::rt::Context& c, uint64_t& next_deadline);

// What Shinobi's timer set-up (0x8C0B4958) does: timer 0 stopped, counting at
// Pφ/64 with no interrupt, from 0xFFFFFFFF with 0xFFFFFFFF to reload, started.
void start_free_running_timer0();
// Timer 0's counter, as a read of TCNT0 gives it.
uint32_t timer0_count();

// DMA channel 2 as programmed: its source, its count of 32-byte blocks, its
// control register and the controller's operation register.
struct Dma2 {
    uint32_t sar, dmatcr, chcr, dmaor;

    enum SourceMode { fixed, increment, decrement, reserved };
    SourceMode source_mode() const { return static_cast<SourceMode>((chcr >> 12) & 3u); }
    uint32_t source_at(uint32_t offset) const {
        switch (source_mode()) {
        case increment: return sar + offset;
        case decrement: return sar - offset;
        default: return sar;
        }
    }
};
Dma2 dma_channel2();
// Channel 2 has moved the given bytes. Update SAR2, drain DMATCR2 and set CHCR2.TE.
void end_dma_channel2(uint32_t bytes);

}  // namespace dreamcast
