// Interrupt delivery: the system bus's events reach the handlers the code
// installed, as the console's interrupt controller would deliver them, at
// the points where lifted code polls (guest.hpp). And the video timing: the
// vertical blank, 60 times a second of guest time unless the game's port asks
// for another rate.
#pragma once

#include <cstdint>

namespace dreamcast {

// Installs the service and starts the video clock.
void start_interrupts();
// An event was raised: have the next poll look.
void interrupt_pending();
// The vertical blank's rate, in blanks a second of guest time (60, the
// console's). A rate of zero selects the 1 ms period used by unlimited
// mode. Any thread.
void set_blank_rate(double hz);
// That rate, in blanks a second (1000 for the 1 ms period). Any thread.
double blank_rate();
// How long the game has waited for its time since the program began, in nanoseconds: counted while asked for
// (count_idle; QILIN_EXACT's clock has none). Any thread.
void count_idle(bool on);
uint64_t idle_ns();

}  // namespace dreamcast
